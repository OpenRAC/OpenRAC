// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A frame's command buffers: begun, timed, ended and handed to the graphics queue.

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <volk.h>

#include "common/breadcrumbs.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/commands/graph_queue.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace {

namespace render_opt = renderer::render_opt;

}  // namespace

void begin_buffers() {
    Frame& f = frame();

    gpu_reset(f);
    material_reset(f);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};

    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    require_success(vkBeginCommandBuffer(f.upload, &begin), "begin upload commands");
    require_success(vkBeginCommandBuffer(f.main, &begin), "begin frame commands");
    ++g->recording;

    // Mark the start of both buffers for the device-loss report.
    if (g->gpu_breadcrumbs) {
        record_gpu_breadcrumb(f.upload, "upload commands", false);
        record_gpu_breadcrumb(f.main, "frame commands", false);
    }

    tracy_gpu_collect();
    const bool reset = f.timestamps != VK_NULL_HANDLE && f.timestamp_used == 0;

    // The frame's first begin resets its query pool before any query is written.
    if (reset) {
        NativeCommandEncoder{f.upload}.reset_query_pool(f.timestamps, 0, kTimestamps);
        count_command(Command::Query);

        // The fragment counts go with the timestamps they pair with.
        if (f.fragments != VK_NULL_HANDLE) {
            NativeCommandEncoder{f.upload}.reset_query_pool(f.fragments, 0, kTimestamps / 2);
            count_command(Command::Query);
        }

        f.frame_timing = Frame::FrameTiming::None;  // a start the pool held is gone with it
    }

    // The whole frame's GPU time from here to the end of `main` (stats::gpu_frame_begin, and the
    // low-latency frames' sleep, which measures it with or without the debug tools). Only
    // into a pool reset here: buffers begun again after a submit within the frame (its
    // sections' queries still in use) would write the frame's queries a second time unreset.
    if (reset && g->timestamp_bits != 0 && (stats::enabled() || g->low_latency)) {
        NativeCommandEncoder{f.upload}
            .write_timestamp(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f.timestamps, kFrameTimestamp);
        count_command(Command::Query);
        f.frame_timing = Frame::FrameTiming::Started;
    }

    g->upload_used = false;
    f.secondary_at = 0;

    // A command buffer begun afresh holds no dynamic state and no binds.
    g->recorded.forget();
}

// Whether that frame's timed sections end their render pass: always while split timing is set,
// else one frame with timed sections in stats::pass_sampling(), decided at its first.
bool split_for(std::uint64_t serial) {
    // Split timing on the command line splits every frame.
    if (g->split_pass_timing) {
        return true;
    }

    const int every = stats::pass_sampling();

    // Sampling off: no frame is split.
    if (every <= 0) {
        return false;
    }

    // A new frame decides once whether it is the one in `every` to split.
    if (serial != g->split_serial) {
        g->split_serial = serial;
        g->split_now = ++g->timed_frames % static_cast<std::uint64_t>(every) == 0;
    }

    return g->split_now;
}

namespace {

#if defined(OPENRAC_GPU_MARKERS)

// Labels the commands of section `section` of frame `serial` in a GPU debugger, when markers are
// asked for.
void begin_timing_label(Frame& f, std::uint64_t serial, int section) {
    // Only when markers are asked for and the device can label.
    if (!env::flag(env::Var::GpuMarkers)
        || !NativeCommandEncoder::supports_begin_debug_utils_label()) {
        return;
    }

    const auto name = stats::gpu_section_name(serial, section);
    VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};

    label.pLabelName = name.c_str();
    label.color[0] = 0.25f;
    label.color[1] = 0.6f;
    label.color[2] = 0.9f;
    label.color[3] = 1;
    NativeCommandEncoder{g->gpu.timing_upload ? f.upload : f.main}.begin_debug_utils_label(&label);
    count_command(Command::Other);
}

#endif

}  // namespace

bool timing_begin(std::uint64_t serial, int section) {
    // Deferred passes receive GPU timestamps when the shared plan executes.
    if (collecting_surface_chain()) {
        return false;
    }

    // No GPU timing without a context or timestamp support.
    if (!g || !g->timestamp_bits) {
        return false;
    }

    gpu_flush_draws();
    auto& f = frame();

    // One section at a time, and each takes two queries below the frame's own (kFrameTimestamp).
    if (f.active_timing >= 0 || f.timestamp_used + 2 > kFrameTimestamp) {
        return false;
    }

    // Split, the section's first draw begins a pass of its own (which loads what the last one
    // stored): the timestamp lies between passes, where a tile-based GPU measures it.
    const bool split = split_for(serial);

    // A split section ends the open pass so its timestamp lies between passes.
    if (split) {
        end_rendering(PassEnd::Timing);
    }

    f.active_timing = static_cast<int>(f.timings.size());
    f.timings.push_back({serial, section, f.timestamp_used, split});

    // Split, no pass is open around the section: its fragments can be counted, in `main`.
    if (split && f.fragments != VK_NULL_HANDLE && !g->gpu.timing_upload) {
        NativeCommandEncoder{f.main}.begin_query(f.fragments, f.timestamp_used / 2);
        count_command(Command::Query);
        f.timings.back().counted = true;
    }

#if defined(OPENRAC_GPU_MARKERS)
    begin_timing_label(f, serial, section);
#endif
    // Bound both ends at command completion. A TOP start followed by a
    // BOTTOM end includes earlier in-flight work, so adjacent scopes can
    // overlap and their sum inflates when a pass is split into subpasses.
    // This measures completion intervals, without serialising the passes.
    NativeCommandEncoder{g->gpu.timing_upload ? f.upload : f.main}
        .write_timestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timestamps, f.timestamp_used);
    count_command(Command::Query);
    f.timestamp_used += 2;

    return true;
}

void timing_end() {
    // No context, so no section was begun.
    if (!g) {
        return;
    }

    gpu_flush_draws();
    auto& f = frame();

    // No section is open.
    if (f.active_timing < 0) {
        return;
    }

    auto& timing = f.timings[static_cast<std::size_t>(f.active_timing)];

    // A split section ends its pass too, so its timestamp lies between passes.
    if (timing.split) {
        end_rendering(PassEnd::Timing);
    }

    // The fragment count ends where it began, between passes.
    if (timing.counted) {
        NativeCommandEncoder{f.main}.end_query(f.fragments, timing.first / 2);
        count_command(Command::Query);
    }

    NativeCommandEncoder{g->gpu.timing_upload ? f.upload : f.main}
        .write_timestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timestamps, timing.first + 1);
    count_command(Command::Query);
#if defined(OPENRAC_GPU_MARKERS)
    // Close the section's debugger label.
    if (env::flag(env::Var::GpuMarkers) && NativeCommandEncoder::supports_end_debug_utils_label()) {
        NativeCommandEncoder{g->gpu.timing_upload ? f.upload : f.main}.end_debug_utils_label();
        count_command(Command::Other);
    }
#endif
    timing.complete = true;
    f.active_timing = -1;
}

namespace {

// Reads the two timestamps from `first` in `f`'s query pool into `values`; false when the results
// are not ready yet.
bool read_timestamps(const Frame& f, std::uint32_t first, std::array<std::uint64_t, 2>& values) {
    return vkGetQueryPoolResults(
               g->device,
               f.timestamps,
               first,
               2,
               sizeof(values),
               values.data(),
               sizeof(std::uint64_t),
               VK_QUERY_RESULT_64_BIT
           )
           == VK_SUCCESS;
}

// Reports the whole frame's time from its two timestamps, ticks masked by `mask`; nothing when
// the results are not ready yet.
void report_frame_time(const Frame& f, std::uint64_t mask) {
    std::array<std::uint64_t, 2> values{};

    // Results not ready yet leave the frame's time unreported.
    if (!read_timestamps(f, kFrameTimestamp, values)) {
        return;
    }

    const double ticks = static_cast<double>((values[1] - values[0]) & mask);
    const double ms = ticks * g->properties.limits.timestampPeriod / 1e6;

    // Only a frame stats knows of gets its time.
    if (f.frame_serial != stats::kNoFrame) {
        stats::gpu_frame_result(f.frame_serial, ms);
    }

    // The low-latency frames' sleep is worked out from it (latency_sleep.h).
    if (g->low_latency) {
        g->latency.sleep.gpu_frame(ms / 1000.0);
    }
}

// Reports section `timing`'s time and, when counted, its fragments; it stays unreported for a
// later frame when the results are not ready yet.
void report_section(const Frame& f, Frame::Timing& timing, std::uint64_t mask) {
    std::array<std::uint64_t, 2> values{};

    // Results not ready yet leave the section for a later frame.
    if (!read_timestamps(f, timing.first, values)) {
        return;
    }

    const double ticks = static_cast<double>((values[1] - values[0]) & mask);

    // Tell stats this section was timed with its pass split.
    if (timing.split) {
        stats::gpu_passes_split(timing.serial);
    }

    // The section's fragment shader invocations, when they were counted.
    std::uint64_t fragments = 0;

    // The fragment count is read only for sections that counted it.
    if (timing.counted
        && vkGetQueryPoolResults(
               g->device,
               f.fragments,
               timing.first / 2,
               1,
               sizeof(fragments),
               &fragments,
               sizeof(fragments),
               VK_QUERY_RESULT_64_BIT
           ) == VK_SUCCESS) {
        stats::gpu_fragments(timing.serial, timing.section, static_cast<double>(fragments));
    }

    stats::gpu_result(
        timing.serial, timing.section, ticks * g->properties.limits.timestampPeriod / 1e6
    );
    timing.reported = true;
}

}  // namespace

void timing_results(Frame& f) {
    gpu_results(f);
    const auto mask =
        g->timestamp_bits == 64 ? UINT64_MAX : (std::uint64_t{1} << g->timestamp_bits) - 1;

    // The whole frame's two timestamps are read back once its end was written.
    if (f.frame_timing == Frame::FrameTiming::Ended) {
        report_frame_time(f, mask);
    }

    f.frame_timing = Frame::FrameTiming::None;

    // Each section ended and not yet reported has its two timestamps read back.
    for (auto& timing : f.timings) {
        // Open sections and ones already reported are skipped.
        if (!timing.complete || timing.reported) {
            continue;
        }

        report_section(f, timing, mask);
    }
}

namespace {

// Ends the fragment query of a section still open: a query ends in the buffer it began in, so the
// section loses its fragment count.
void end_open_query(Frame& f) {
    // Only an open section that counts.
    if (f.active_timing < 0 || !f.timings[static_cast<std::size_t>(f.active_timing)].counted) {
        return;
    }

    auto& timing = f.timings[static_cast<std::size_t>(f.active_timing)];

    NativeCommandEncoder{f.main}.end_query(f.fragments, timing.first / 2);
    count_command(Command::Query);
    timing.counted = false;
}

// Orders the upload copies before main. GPU culling exports its own indirect and vertex ranges.
void record_upload_order(const Frame& f) {
    const bool tight = render_opt::enabled(render_opt::Opt::VkTightSync);
    VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    VkPipelineStageFlags source = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkPipelineStageFlags destination = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    m.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

    // The tight path only needs transfer writes after the culling graph exports its outputs.
    if (tight) {
        source = VK_PIPELINE_STAGE_TRANSFER_BIT;
        destination = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                      | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                      | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        m.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT
                          | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT
                          | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                          | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    }

    NativeCommandEncoder{f.upload}
        .pipeline_barrier(source, destination, 0, 1, &m, 0, nullptr, 0, nullptr);
    count_barrier(source, destination, "upload order");
}

// Ends the frame's upload, main and (when it has one) present buffers, after the frame's end
// timestamp and the device-loss report's marks.
void end_frame_buffers(Frame& f, VkCommandBuffer present) {
    // The frame's work ends here, outside any render pass (end_rendering above).
    if (f.frame_timing == Frame::FrameTiming::Started) {
        NativeCommandEncoder{f.main}.write_timestamp(
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timestamps, kFrameTimestamp + 1
        );
        count_command(Command::Query);
        f.frame_timing = Frame::FrameTiming::Ended;
        f.frame_serial = stats::gpu_frame_begin();
    }

    // Mark the end of both buffers for the device-loss report.
    if (g->gpu_breadcrumbs) {
        record_gpu_breadcrumb(f.upload, "upload commands", true);
        record_gpu_breadcrumb(f.main, "frame commands", true);
    }

    require_success(vkEndCommandBuffer(f.upload), "end upload commands");
    require_success(vkEndCommandBuffer(f.main), "end frame commands");

    // A present buffer, when the frame has one, is ended here too.
    if (present != VK_NULL_HANDLE) {
        // Mark its end for the device-loss report.
        if (g->gpu_breadcrumbs) {
            record_gpu_breadcrumb(present, "present commands", true);
        }

        require_success(vkEndCommandBuffer(present), "end present commands");
    }
}

// Submits the frame's buffers in the order `schedule` gives, signalling its fence.
void queue_frame(Frame& f, const renderer::graph::FrameSubmissionPlan& schedule) {
    require_success(vkResetFences(g->device, 1, &f.fence), "reset frame fence");

    // The submission, traced on its own.
    {
        const profiling::Zone queue_trace("Queue submit");
        crash::breadcrumb("Vulkan submit frame");
        require_success(submit_graph_queue(g->queue, schedule, f.fence), "submit frame");
        crash::breadcrumb("Vulkan frame submission accepted");
    }

    f.submitted = true;
    f.lifetime.submitted();
    g->last_submitted_recording = g->recording;
    ++g->submission.submits;
}

}  // namespace

void submit(
    VkSemaphore wait_semaphore,
    VkSemaphore signal,
    bool wait,
    VkCommandBuffer present,
    const std::optional<renderer::graph::PresentImage>& presentation
) {
    crash::breadcrumb("Vulkan prepare frame submission");
    require_surface_execution();
    const profiling::Zone trace("Vulkan submit");

    end_rendering(PassEnd::Submit);
    Frame& f = frame();

    end_open_query(f);
    gpu_record();
    tracy_gpu_end_commands();
    record_upload_order(f);
    end_frame_buffers(f, present);
    const auto schedule = [&] {
        const profiling::Zone schedule_trace("Compile frame submission");
        return renderer::graph::FrameSubmissionPlan::compile(
            std::bit_cast<std::uint64_t>(f.upload),
            std::bit_cast<std::uint64_t>(f.main),
            std::bit_cast<std::uint64_t>(present),
            std::bit_cast<std::uint64_t>(wait_semaphore),
            std::bit_cast<std::uint64_t>(signal),
            presentation
        );
    }();

    // A plan that does not compile cannot be submitted, so recording fails.
    if (!schedule) {
        throw RecordingFailure(schedule.error().message);
    }

    queue_frame(f, *schedule);

    // A caller that waits gets the frame's results and its buffers begun again for more work.
    if (wait) {
        crash::breadcrumb("Vulkan wait for submitted frame");
        require_success(
            vkWaitForFences(g->device, 1, &f.fence, VK_TRUE, UINT64_MAX), "wait for submitted frame"
        );
        // Counter collection still needs the completed submission's marker and signalled fence.
        timing_results(f);
        f.submitted = false;
        require_success(vkResetCommandPool(g->device, f.pool, 0), "reset completed frame pool");
        begin_buffers();
    }
}

VkCommandBuffer present_cmd() {
    Frame& f = frame();

    // The present's buffer is the frame slot's, made the first time, reset with its pool.
    if (f.present == VK_NULL_HANDLE) {
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

        alloc.commandPool = f.pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;

        // No buffer: the copy to the screen goes into `main`.
        if (!check(vkAllocateCommandBuffers(g->device, &alloc, &f.present), "a present buffer")) {
            f.present = VK_NULL_HANDLE;
            return VK_NULL_HANDLE;
        }
    }

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};

    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    require_success(vkBeginCommandBuffer(f.present, &begin), "begin present commands");

    // Mark its start for the device-loss report.
    if (g->gpu_breadcrumbs) {
        record_gpu_breadcrumb(f.present, "present commands", false);
    }

    return f.present;
}

void flush_and_wait() {
    ++g->measures.flushes;
    submit(VK_NULL_HANDLE, VK_NULL_HANDLE, true);
}

}  // namespace openrac::vk::detail
