// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Records bounded GPU progress markers for device-loss diagnostics.
#include <algorithm>
#include <format>

#include "common/breadcrumbs.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

void setup_gpu_breadcrumbs() {
    // The renderer turned breadcrumbs off for this run, so none are set up.
    if (!g->allow_gpu_breadcrumbs) {
        return;
    }

    // Markers need either AMD's buffer marker or NVIDIA's checkpoints with the query to read them
    // back.
    if (!NativeCommandEncoder::supports_write_buffer_marker()
        && !(NativeCommandEncoder::supports_set_checkpoint() && vkGetQueueCheckpointDataNV)) {
        diagnostic("GPU breadcrumbs unavailable on this Vulkan device");
        return;
    }

    auto state = std::make_unique<GpuBreadcrumbs>();

    state->nvidia = NativeCommandEncoder::supports_set_checkpoint() && vkGetQueueCheckpointDataNV;

    // NVIDIA checkpoints carry the ID themselves; AMD markers need a host-visible buffer to write
    // into.
    if (!state->nvidia) {
        VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

        buffer.size = state->markers.size() * sizeof(std::uint32_t);
        buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo allocation{};

        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        allocation.flags =
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        allocation.requiredFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VmaAllocationInfo memory{};

        const auto result = vmaCreateBuffer(
            g->allocator, &buffer, &allocation, &state->buffer, &state->allocation, &memory
        );

        // Without the marker buffer there is nowhere for the GPU to write, so breadcrumbs stay off.
        if (result != VK_SUCCESS) {
            diagnostic(
                std::format(
                    "GPU breadcrumbs unavailable: marker buffer allocation ({})", int(result)
                )
            );
            return;
        }

        auto* words = static_cast<std::uint32_t*>(memory.pMappedData);

        std::fill_n(words, state->markers.size(), 0u);
        state->mapped = words;
    }

    diagnostic(
        state->nvidia ? "GPU breadcrumbs enabled (NVIDIA checkpoints)"
                      : "GPU breadcrumbs enabled (AMD buffer markers)"
    );
    g->gpu_breadcrumbs = std::move(state);
}

void record_gpu_breadcrumb(VkCommandBuffer command, std::string_view pass, bool end) {
    auto& state = *g->gpu_breadcrumbs;
    const std::scoped_lock lock(state.mutex);

    // ID 0 means an empty slot, so the counter skips it when it wraps.
    if (++state.next == 0) {
        ++state.next;
    }

    const auto slot = state.next % state.markers.size();
    auto& marker = state.markers[slot];

    marker.id = state.next;
    marker.recording = g->recording;
    // Inspect the slot directly: frame() can start a recording and re-enter this function.
    const auto& current = g->frames[static_cast<std::size_t>(g->frame)];

    // Name the frame's command buffer the marker went into, for the report.
    if (command == current.upload) {
        marker.buffer = "upload";
    } else if (command == current.main) {
        marker.buffer = "main";
    } else if (command == current.present) {
        marker.buffer = "present";
    } else {
        marker.buffer = "other";
    }

    marker.end = end;
    const auto length = pass.copy(marker.pass.data(), marker.pass.size() - 1);

    marker.pass[length] = '\0';

    // NVIDIA takes the ID as a checkpoint; AMD writes it into the marker's slot of the buffer, at
    // the top of the pipe for a begin and the bottom for an end.
    if (state.nvidia) {
        // The driver uses this integer token as opaque data and never dereferences it.
        NativeCommandEncoder{command}.set_checkpoint(
            // NOLINTNEXTLINE(performance-no-int-to-ptr): Vulkan takes the checkpoint ID as a pointer
            reinterpret_cast<const void*>(std::uintptr_t(marker.id))
        );
    } else {
        NativeCommandEncoder{command}.write_buffer_marker(
            end ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            state.buffer,
            slot * sizeof(std::uint32_t),
            marker.id
        );
    }
}

namespace {

// Writes one marker the GPU reached, with the pipeline stage it was reached at.
void report_marker(const GpuBreadcrumbs::Marker& marker, VkPipelineStageFlags stage) {
    diagnostic(
        std::format(
            "GPU breadcrumb: recording {}, {} buffer, CPU marker ID {}, {} {} (stage {:#x})",
            marker.recording,
            marker.buffer,
            marker.id,
            marker.end ? "end" : "begin",
            marker.pass.data(),
            stage
        )
    );
}

// Reports NVIDIA's last checkpoints; true when one still matched its marker.
bool report_checkpoints(const GpuBreadcrumbs& state) {
    std::array<VkCheckpointDataNV, 64> checkpoints{};
    bool found = false;

    // Every entry needs its type set before the driver fills it. 64 is how many checkpoints are
    // read.
    for (auto& checkpoint : checkpoints) {
        checkpoint.sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV;
    }

    std::uint32_t count = checkpoints.size();

    vkGetQueueCheckpointDataNV(g->queue, &count, checkpoints.data());

    // Report each checkpoint whose ID still matches the marker in its slot.
    for (std::size_t i = 0; i < std::min<std::size_t>(count, checkpoints.size()); ++i) {
        const auto& checkpoint = checkpoints[i];
        const auto id = reinterpret_cast<std::uintptr_t>(checkpoint.pCheckpointMarker);
        const auto& marker = state.markers[id % state.markers.size()];

        // An ID of 0 or one whose slot was reused since has no marker to report.
        if (id && id == marker.id) {
            report_marker(marker, checkpoint.stage);
            found = true;
        }
    }

    return found;
}

// Reports the IDs AMD's GPU wrote into the mapped buffer, newest first; true when one matched.
bool report_buffer_markers(const GpuBreadcrumbs& state) {
    diagnostic("GPU breadcrumbs: newest CPU marker ID first; GPU execution order may differ");
    // Keep both kinds of boundary: top of pipe can be ahead of completed work.
    // A short history (eight of each) also keeps the previous recording when a submit fails.
    std::array<unsigned, 2> remaining{8, 8};
    auto id = state.next;
    bool found = false;

    // Walk the slots from the newest ID back, once round the ring at most.
    for (std::size_t i = 0; i < state.markers.size(); ++i, --id) {
        // ID 0 is never used, so step over it.
        if (id == 0) {
            --id;
        }

        const auto slot = id % state.markers.size();
        const auto& marker = state.markers[slot];

        // After device loss the mapped contents are best effort. Reject stale slots.
        if (marker.id == id && state.mapped[slot] == id && remaining[marker.end] != 0) {
            report_marker(
                marker,
                marker.end ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT
                           : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
            );
            found = true;
            --remaining[marker.end];
        }

        // Stop once enough of both begins and ends are reported.
        if (remaining[0] == 0 && remaining[1] == 0) {
            break;
        }
    }

    return found;
}

}  // namespace

void report_gpu_breadcrumbs() {
    diagnostic(
        std::format(
            "GPU progress: current recording {}, last frame recording accepted by vkQueueSubmit {} "
            "(acceptance does not imply completion)",
            g->recording,
            g->last_submitted_recording
        )
    );

    // Breadcrumbs were never set up, so there is nothing more to read.
    if (!g->gpu_breadcrumbs) {
        diagnostic("GPU progress markers unavailable or disabled");
        return;
    }

    crash::failure_breadcrumb("Vulkan query GPU breadcrumbs");
    auto& state = *g->gpu_breadcrumbs;
    const std::scoped_lock lock(state.mutex);
    // NVIDIA reports its last checkpoints; AMD leaves the IDs the GPU wrote in the mapped buffer.
    const bool found = state.nvidia ? report_checkpoints(state) : report_buffer_markers(state);

    // Say so when neither path found a marker the GPU had reached.
    if (!found) {
        diagnostic("GPU breadcrumbs: no recent executed markers recovered");
    }
}

}  // namespace openrac::vk::detail
