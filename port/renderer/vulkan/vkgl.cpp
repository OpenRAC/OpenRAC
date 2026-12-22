// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// renderer/gl/gl.h and renderer/world/gl_world.h carried out with Vulkan (vkgl.h says how GL's
// model becomes Vulkan's). Two command buffers a frame: `upload`, where what changes a texture
// nothing this frame has used yet goes (so it needs no pause of the drawing), run first, then
// `main`, where everything else goes in GL's order. Every image keeps the layout it was last left
// in, and is moved to the one an operation needs right before it.
//
// This file holds the backend's state `g` and the functions vkgl.h declares (get_proc is in
// vkgl_gl.cpp, beside the table); the rest is in the vkgl_*.cpp files, by concern, which share
// vkgl_internal.h.

#include "renderer/vulkan/vkgl.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <format>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <volk.h>

#include <SDL3/SDL.h>

#include "common/breadcrumbs.h"
#include "common/crash.h"
#include "common/env.h"
#include "common/log.h"
#include "common/precise_wait.h"
#include "common/stats.h"
#include "renderer/gl/gpu_draw.h"
#include "renderer/vulkan/vkgl_internal.h"

namespace openrac::vkgl {

namespace detail {

using namespace openrac::gl;

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the open context, shared by every file of the backend; its move to a state object is P3-03
Context* g = nullptr;

void diagnostic(std::string_view message) {
    crash::note_vulkan(message);
    log::verbose("{}", message);
}

namespace {

// A name for each kind of faulting address VK_EXT_device_fault defines.
struct FaultAddressName {
    VkDeviceFaultAddressTypeEXT type;  // The kind.
    std::string_view name;             // The words the report uses for it.
};

constexpr std::array<FaultAddressName, 7> kFaultAddressNames{{
    {VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT, "unspecified"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT, "invalid GPU memory read"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT, "invalid GPU memory write"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT, "invalid GPU instruction fetch"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT,
     "instruction pointer (unknown relation to fault)"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT, "invalid instruction pointer"},
    {VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT, "instruction pointer at fault"},
}};

// Returns the words the fault report uses for an address's kind.
std::string_view fault_address_type(VkDeviceFaultAddressTypeEXT type) {
    const auto found = std::find_if(
        kFaultAddressNames.begin(),
        kFaultAddressNames.end(),
        [type](const FaultAddressName& entry) { return entry.type == type; }
    );

    return found != kFaultAddressNames.end() ? found->name : "unrecognized address type";
}

// Returns a fixed-size text field of the fault report up to its first null.
std::string_view fault_text(std::span<const char> field) {
    const std::string_view bytes(field.data(), field.size());

    return bytes.substr(0, bytes.find('\0'));
}

// Writes one line per faulting address the driver gave, up to what `addresses` holds.
void report_fault_addresses(
    std::span<const VkDeviceFaultAddressInfoEXT> addresses, std::uint32_t count
) {
    // One line per faulting address, up to what the array holds.
    for (std::size_t i = 0; i < std::min<std::size_t>(count, addresses.size()); ++i) {
        const auto& address = addresses[i];

        diagnostic(
            std::format(
                "GPU fault address: {} (type {}), reported {:#x}, precision {:#x}",
                fault_address_type(address.addressType),
                int(address.addressType),
                address.reportedAddress,
                address.addressPrecision
            )
        );
    }
}

// Writes one line per vendor record the driver gave, up to what `vendor` holds.
void report_fault_vendors(std::span<const VkDeviceFaultVendorInfoEXT> vendor, std::uint32_t count) {
    // One line per vendor record, up to what the array holds.
    for (std::size_t i = 0; i < std::min<std::size_t>(count, vendor.size()); ++i) {
        const auto& entry = vendor[i];

        diagnostic(
            std::format(
                "GPU fault vendor: {}, code {:#x}, data {:#x}",
                fault_text(entry.description),
                entry.vendorFaultCode,
                entry.vendorFaultData
            )
        );
    }
}

// Only query a lost device once. Fixed storage bounds the report even if the driver has more data.
void report_device_fault() {
    // The first caller reports; with no context there is nothing to ask.
    if (!g || g->device_fault_reported.test_and_set(std::memory_order_relaxed)) {
        return;
    }

    report_gpu_breadcrumbs();

    // Without the extension the driver cannot say why the device was lost.
    if (!g->device || !g->device_fault_enabled || !vkGetDeviceFaultInfoEXT) {
        diagnostic("GPU fault: cause unavailable (VK_EXT_device_fault unavailable)");
        return;
    }

    crash::failure_breadcrumb("Vulkan query device fault");
    std::array<VkDeviceFaultAddressInfoEXT, 8> addresses{};
    std::array<VkDeviceFaultVendorInfoEXT, 4> vendor{};
    VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};

    counts.addressInfoCount = addresses.size();
    counts.vendorInfoCount = vendor.size();
    VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};

    info.pAddressInfos = addresses.data();
    info.pVendorInfos = vendor.data();
    const auto result = vkGetDeviceFaultInfoEXT(g->device, &counts, &info);

    // VK_INCOMPLETE still fills what fits in the fixed arrays, so only other results stop here.
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
        diagnostic(
            std::format("GPU fault: cause unavailable (driver query failed: {})", int(result))
        );
        return;
    }

    const auto summary = fault_text(info.description);

    diagnostic(
        std::format(
            "GPU fault: driver description: {}; {} address record(s), {} vendor record(s){}",
            summary.empty() ? "(none)" : summary,
            counts.addressInfoCount,
            counts.vendorInfoCount,
            result == VK_INCOMPLETE ? " (partial details)" : ""
        )
    );
    report_fault_addresses(addresses, counts.addressInfoCount);
    report_fault_vendors(vendor, counts.vendorInfoCount);
}

// A name for each result the port meets most.
struct ResultName {
    VkResult result;   // The result.
    const char* name;  // Its name in the log.
};

constexpr std::array<ResultName, 7> kResultNames{{
    {VK_ERROR_DEVICE_LOST, "VK_ERROR_DEVICE_LOST"},
    {VK_ERROR_OUT_OF_HOST_MEMORY, "VK_ERROR_OUT_OF_HOST_MEMORY"},
    {VK_ERROR_OUT_OF_DEVICE_MEMORY, "VK_ERROR_OUT_OF_DEVICE_MEMORY"},
    {VK_ERROR_INITIALIZATION_FAILED, "VK_ERROR_INITIALIZATION_FAILED"},
    {VK_ERROR_SURFACE_LOST_KHR, "VK_ERROR_SURFACE_LOST_KHR"},
    {VK_ERROR_OUT_OF_DATE_KHR, "VK_ERROR_OUT_OF_DATE_KHR"},
    {VK_ERROR_FORMAT_NOT_SUPPORTED, "VK_ERROR_FORMAT_NOT_SUPPORTED"},
}};

// Returns the name of `result` for the log: one of kResultNames, else "VkResult".
const char* result_name(VkResult result) {
    const auto found =
        std::find_if(kResultNames.begin(), kResultNames.end(), [result](const ResultName& entry) {
            return entry.result == result;
        });

    return found != kResultNames.end() ? found->name : "VkResult";
}

}  // namespace

bool check(VkResult result, const char* what) {
    // Success needs no log.
    if (result == VK_SUCCESS) {
        return true;
    }

    // Name the results the port meets most; any other is logged by its number.
    const char* name = result_name(result);

    const auto message = std::format("Vulkan {}: {} ({})", what, name, int(result));

    crash::failure_breadcrumb(message);
    crash::note_vulkan(message);
    log::error("{}", message);

    // A lost device is the one result whose cause the driver can describe.
    if (result == VK_ERROR_DEVICE_LOST) {
        report_device_fault();
    }

    return false;
}

}  // namespace detail

using namespace detail;

BulkTextureUpload::BulkTextureUpload(std::size_t estimated_bytes) {
    static const bool disabled = env::flag(env::Var::VkBulkTextureUploadOff);

    m_enabled =
        g && !disabled && estimated_bytes > kBulkTextureBatchBytes && !g->bulk_texture_upload;

    // Only one batch runs at a time; nested or small uploads go the ordinary way.
    if (m_enabled) {
        g->bulk_texture_upload = true;
    }
}

BulkTextureUpload::~BulkTextureUpload() {
    // Only the upload that turned batching on turns it off.
    if (m_enabled) {
        g->bulk_texture_upload = false;
    }
}

void BulkTextureUpload::finish() {
    // Staged texture bytes must reach the GPU before the batch ends.
    if (m_enabled && frame().bulk_texture_used != 0) {
        flush_and_wait();
        frame().bulk_texture_used = 0;
    }
}

// ---- The device, the screen and the frames ----

// Back in the foreground: the window SDL holds is a new one (Android).
bool SDLCALL on_event(void*, SDL_Event* event) {
    // A new window after the foreground means the old surface is gone.
    if (g != nullptr && event->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        g->surface_lost = true;
    }

    return true;
}

// Whether the vendor's GPUs draw in tiles (tile_based()): Arm, Qualcomm, Apple and Imagination.
// OPENRAC_TILE_BASED decides instead when it is set: 1 for yes, anything else for no.
bool guess_tile_based(std::uint32_t vendor) {
    // The variable wins over the vendor guess.
    if (const auto chosen = env::value(env::Var::TileBased)) {
        return *chosen == "1";
    }

    constexpr std::array<std::uint32_t, 4> kTiled = {0x13B5, 0x5143, 0x106B, 0x1010};

    return std::find(kTiled.begin(), kTiled.end(), vendor) != kTiled.end();
}

// Whether passes go on the CPU tape rather than secondary buffers (vk-pass-tape): on Adreno
// before 650, whose low-resolution Z is off for a pass run from a secondary buffer. The device
// name reads "Adreno (TM) 610" (Qualcomm) or "Turnip Adreno (TM) 610" (Mesa). OPENRAC_PASS_TAPE
// decides instead when it is set: 1 for yes, anything else for no.
bool guess_pass_tape(std::uint32_t vendor, std::string_view name) {
    // The variable wins over the vendor guess.
    if (const auto chosen = env::value(env::Var::PassTape)) {
        return *chosen == "1";
    }

    constexpr std::uint32_t kQualcomm = 0x5143;
    constexpr std::string_view kAdreno = "Adreno (TM) ";
    const auto at = name.find(kAdreno);

    // Another vendor's GPU, or a name without the model.
    if (vendor != kQualcomm || at == std::string_view::npos) {
        return false;
    }

    // The first Adreno with low-resolution Z in secondary buffers (Qualcomm's and Mesa's docs).
    constexpr int kFirstSecondaryLrz = 650;
    int model = 0;
    const char* digits = name.data() + at + kAdreno.size();

    std::from_chars(digits, name.data() + name.size(), model);

    return model > 0 && model < kFirstSecondaryLrz;
}

namespace {

// Startup reports recording/allocation failures through open()'s existing error return.
bool begin_initial_frame(int width, int height, std::string& error) {
    // Any exception from recording or allocation becomes open()'s error.
    try {
        g->drawable_width = width;
        g->drawable_height = height;

        tracy_gpu_open();
        begin_buffers();

        // The initial attachments and dummy descriptors must exist before recording any draw.
        if (!make_dummies() || !make_default_framebuffer(std::max(width, 1), std::max(height, 1))) {
            error = "could not make the default framebuffer";
            return false;
        }

        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
        return false;
    }
}

// Loads the Vulkan functions: through the embedder's getter when it gives one, else the
// system's loader.
VkResult load_vulkan(const Config& config) {
    // The embedder's getter is taken as it is.
    if (config.get_instance_proc_addr != nullptr) {
        volkInitializeCustom(
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(config.get_instance_proc_addr)
        );
        return VK_SUCCESS;
    }

    return volkInitialize();
}

// Makes the device, the frame slots and the swapchain, on the thread the embedder's device_work
// picks; `ok` false (the instance or surface failed) only takes down what was made. Returns
// whether everything was made.
bool make_device_and_frames(
    const Config& config, bool ok, int width, int height, std::string& error
) {
    // Makes the device, the frame slots and the swapchain; called on the thread device_work picks.
    const auto create_device_and_frames = [&] {
        crash::breadcrumb("Vulkan device and frame slots");
        ok = ok && pick_device(error) && make_device(error) && make_frames()
             && begin_initial_frame(width, height, error);

        // A failed swapchain is retried at the first frame shown.
        if (ok && config.window != nullptr && !make_swapchain()) {
            // Minimised at the start: the swapchain comes with the first frame shown.
            g->swapchain_stale = true;
        }

        // A partial device is taken down here, on the thread that made it.
        if (!ok) {
            destroy_all();
        }
    };

    // The embedder may run device creation on a thread of its own.
    if (ok && config.device_work != nullptr) {
        config.device_work(create_device_and_frames);
    } else {
        create_device_and_frames();
    }

    return ok;
}

// The rest of open once the device is made: the device's traits, GL's defaults and the logs.
void finish_open(const Config& config, bool validation) {
    describe_device();
    g->tile_based = guess_tile_based(g->properties.vendorID);
    g->pass_tape = guess_pass_tape(g->properties.vendorID, g->properties.deviceName);
    g->split_pass_timing = env::flag(env::Var::GpuPassTiming);

    // GPU pass timing needs timestamp queries, which some queues lack.
    if (g->timestamp_bits) {
        stats::set_gpu_hooks({timing_begin, timing_end, nullptr});
    }

    // GL's defaults that are not zero.
    g->state.viewport[2] = g->state.scissor[2] = g->default_width;
    g->state.viewport[3] = g->state.scissor[3] = g->default_height;
    g->open = true;
    configure_frame_capture();
#if defined(__ANDROID__)
    // Android hands over a new window after the foreground; the watch marks the surface lost.
    if (config.window != nullptr) {
        SDL_AddEventWatch(on_event, nullptr);
    }
#else
    static_cast<void>(config);
#endif
    log::info(
        "vulkan: {} ({}), Vulkan {}{}",
        g->device_name,
        g->driver_version,
        g->api_version,
        validation ? ", with the validation layer" : ""
    );
    diagnostic(
        std::format(
            "Vulkan device: {} ({}), API {}, vendor {:#x}, device {:#x}, queue family {}, target "
            "{}x{}",
            g->device_name,
            g->driver_version,
            g->api_version,
            g->properties.vendorID,
            g->properties.deviceID,
            g->family,
            g->default_width,
            g->default_height
        )
    );
}

}  // namespace

bool open(const Config& config, std::string& error) {
    // Only one context exists at a time.
    if (g != nullptr) {
        error = "a Vulkan context is open already";
        return false;
    }

    const crash::BreadcrumbScope breadcrumbs(-1);

    crash::breadcrumb("Vulkan loader");

    // No loader means no Vulkan at all.
    if (!check(load_vulkan(config), "initialize loader")) {
        error = "no Vulkan loader on this system";
        return false;
    }

    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): g owns the context from open to close
    g = new Context();
    g->window = config.window;
    g->compile_missing_shaders = config.compile_missing_shaders;
    g->interval = config.vsync ? 1 : 0;
    const bool validation = (config.validation || env::flag(env::Var::VulkanValidation))
                            && layer_available("VK_LAYER_KHRONOS_validation");
    crash::breadcrumb("Vulkan instance");
    bool ok = make_instance(config, validation, error);

    // A window needs a surface to present to; a headless context has none.
    if (ok && config.window != nullptr) {
        ok = make_surface(config.window, error);
    }

    int width = config.width;
    int height = config.height;

    // With a window, the drawable's pixel size replaces the configured one.
    if (ok && config.window != nullptr) {
        SDL_GetWindowSizeInPixels(config.window, &width, &height);
    }

    // Any failed step leaves no context behind.
    if (!make_device_and_frames(config, ok, width, height, error)) {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): g owns the context from open to close
        delete g;
        g = nullptr;
        return false;
    }

    finish_open(config, validation);

    return true;
}

void close() {
    // Closing with no context open does nothing.
    if (g == nullptr) {
        return;
    }
#if defined(__ANDROID__)
    SDL_RemoveEventWatch(on_event, nullptr);
#endif
    destroy_all();
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): g owns the context from open to close
    delete g;
    g = nullptr;
}

bool active() {
    return g != nullptr && g->open;
}

bool gpu_driven_active() {
    // GPU-driven draws need indirect draws that start at an instance other than 0.
    if (!active() || !g->features.drawIndirectFirstInstance) {
        return false;
    }

    static const bool& off = stats::probe(
        "OPENRAC_GPU_DRIVEN_OFF", "Reference: CPU instance visibility and direct mesh draws"
    );

    return !off && gpu_make_engine();
}

// Returns the identity a reusable visibility batch must belong to, opening a recording if needed.
std::uint64_t gpu_instance_recording() {
    // CPU rendering has no reusable GPU instance batches.
    if (!gpu_driven_active()) {
        return 0;
    }

    prepare_frame();

    return g->recording;
}

bool extended_dynamic_state_supported() {
    return g && g->extended_dynamic_state;
}

bool indexed_viewports_supported(unsigned count) {
    return active() && g->viewport_index_supported && count > 0
           && count <= g->properties.limits.maxViewports && material_enabled();
}

bool gpu_materials_active() {
    return active() && material_enabled();
}

void indexed_viewports(std::span<const std::array<int, 4>> rectangles) {
    // A request for more viewports than the device has cannot be met.
    if (!rectangles.empty()
        && !indexed_viewports_supported(static_cast<unsigned>(rectangles.size()))) {
        throw std::runtime_error("indexed viewports unavailable");
    }

    gpu_flush_draws();
    g->indexed_viewports.assign(rectangles.begin(), rectangles.end());
    g->bound_pipeline = VK_NULL_HANDLE;
}

renderer::GpuInstanceBatch gpu_instances(
    unsigned source,
    std::span<const renderer::GpuCullBounds> bounds,
    const renderer::GpuCullView& view
) {
    // A view has at most six planes, the sides of a frustum.
    if (view.plane_count > 6) {
        throw std::runtime_error("invalid GPU culling plane count");
    }

    return gpu_make_batch(source, bounds, view);
}

bool draw_gpu_instances(
    renderer::GpuInstanceBatch batch,
    unsigned first,
    unsigned count,
    bool short_indices,
    int base_vertex
) {
    return active() && gpu_submit_draw(batch, first, count, short_indices, base_vertex);
}

bool draw_short_indexed_instances(unsigned first, unsigned count, int instances, int base_vertex) {
    if (!active() || !count || instances <= 0
        || count > static_cast<unsigned>(std::numeric_limits<gl::GLsizei>::max())) {
        return false;
    }
    stats::count(stats::Counter::DrawCalls);
    stats::count(stats::Counter::Triangles, std::uint64_t(count / 3) * instances);
    draw(
        gl::GL_TRIANGLES,
        static_cast<gl::GLsizei>(count),
        instances,
        true,
        gl::GL_UNSIGNED_SHORT,
        std::uintptr_t(first) * sizeof(std::uint16_t),
        base_vertex
    );
    return true;
}

bool draw_gpu_instance_ranges(
    renderer::GpuInstanceBatch page, std::span<const renderer::GpuIndexRange> ranges
) {
    return active() && gpu_submit_ranges(page, ranges);
}

bool draw_indexed_indirect(unsigned arguments, unsigned index_count) {
    // Commands must reside in GPU storage, and the pipeline setup needs a representable index
    // count.
    if (!active() || index_count == 0
        || index_count > static_cast<unsigned>(std::numeric_limits<gl::GLsizei>::max())) {
        return false;
    }

    const auto* buffer = g->buffers.find(arguments);

    // The command contains five uint32 words, written by compute before this call.
    if (!buffer || !buffer->storage || buffer->size < sizeof(VkDrawIndexedIndirectCommand)) {
        return false;
    }

    draw(
        gl::GL_TRIANGLES,
        static_cast<gl::GLsizei>(index_count),
        1,
        true,
        gl::GL_UNSIGNED_INT,
        0,
        0,
        nullptr,
        0,
        arguments
    );

    return true;
}

bool gpu_register_instances(unsigned source, std::span<const renderer::GpuCullBounds> bounds) {
    return active() && gpu_register(source, bounds);
}

void gpu_release_instances() {
    // A context already closed let its buffers go with it (gpu_release).
    if (!active()) {
        return;
    }

    gpu_release_resident();
}

GpuDrawCounters gpu_completed_draws() {
    return active() && stats::enabled() ? g->gpu.completed : GpuDrawCounters{};
}

GpuMaterialCounters gpu_material_counters() {
    return active() ? GpuMaterialCounters{g->bindless_supported, g->material_draws,
        g->material_records, g->material_textures, g->measures.native_draws}
        : GpuMaterialCounters{};
}

// The frame's measures, as gauges of the frame the debug tools are measuring.
namespace {

// The submission counters' gauges, as the change since the last report.
void report_submission_measures() {
    const auto& current = g->submission;
    const auto& previous = g->reported_submission;

    stats::gauge(
        "vk_buffer_zero_fill_bytes",
        double(current.buffer_zero_fill_bytes - previous.buffer_zero_fill_bytes)
    );
    stats::gauge(
        "vk_buffer_mirror_restore_bytes",
        double(current.buffer_mirror_restore_bytes - previous.buffer_mirror_restore_bytes)
    );
    stats::gauge("vk_uniform_uploads", double(current.uniform_uploads - previous.uniform_uploads));
    stats::gauge(
        "vk_uniform_upload_kb",
        double(current.uniform_upload_bytes - previous.uniform_upload_bytes) / 1024.0
    );
    stats::gauge(
        "vk_uniform_writes_skipped",
        double(current.uniform_writes_skipped - previous.uniform_writes_skipped)
    );
    stats::gauge("vk_descriptor_sets", double(current.descriptor_sets - previous.descriptor_sets));
    stats::gauge(
        "vk_descriptor_reuses", double(current.descriptor_reuses - previous.descriptor_reuses)
    );
    g->reported_submission = current;
}

// The draw, material and GPU-driven gauges; their counters start again.
void report_draw_measures(const Measures& m) {
    stats::gauge("vk_draws", static_cast<double>(m.draws));
    stats::gauge("vk_draw_api_calls", double(m.native_draws));
    stats::gauge("vk_material_draws", double(g->material_draws));
    stats::gauge("vk_material_records", double(g->material_records));
    stats::gauge("vk_material_textures", double(g->material_textures));
    g->material_draws = g->material_records = g->material_textures = 0;
    stats::gauge("vk_gpu_instance_batches", double(g->gpu.batches));
    stats::gauge("vk_gpu_instance_candidates", double(g->gpu.candidates));
    stats::gauge("vk_gpu_indirect_commands", double(g->gpu.indirect));
    stats::gauge("vk_gpu_indirect_calls", double(g->gpu.indirect_calls));
    stats::gauge("vk_gpu_indirect_merged", double(g->gpu.merged));
    constexpr std::array<const char*, 10> kBreakNames =
        {"pipeline",
         "descriptors",
         "uniforms",
         "vertices",
         "indices",
         "materials",
         "viewport",
         "dynamic",
         "arguments",
         "material_gap"};

    // One gauge per reason a GPU-driven batch was split.
    for (std::size_t i = 0; i < g->gpu.batch_breaks.size(); ++i) {
        stats::gauge(
            std::string("vk_gpu_batch_break_") + kBreakNames[i], double(g->gpu.batch_breaks[i])
        );
    }

    g->gpu.batch_breaks.fill(0);
    stats::gauge("vk_gpu_completed_recording", double(g->gpu.completed.recording));
    stats::gauge("vk_gpu_completed_draws", double(g->gpu.completed.draws));
    stats::gauge("vk_gpu_completed_triangles", double(g->gpu.completed.triangles));
    stats::gauge("vk_gpu_completed_visible_instances", double(g->gpu.completed.visible_instances));
    stats::gauge("vk_gpu_counter_readback_bytes", double(g->gpu.completed.readback_bytes));
    g->gpu.batches = g->gpu.candidates = g->gpu.indirect = g->gpu.indirect_calls = g->gpu.merged =
        0;
}

// What is allocated in the device-local heaps of `memory`.
VkDeviceSize device_local_bytes(const VkPhysicalDeviceMemoryProperties& memory) {
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};

    vmaGetHeapBudgets(g->allocator, budgets.data());
    VkDeviceSize allocated = 0;

    // Sum what is allocated in the device-local heaps.
    for (unsigned heap = 0; heap < memory.memoryHeapCount; ++heap) {
        // Only device-local heaps count.
        if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            allocated += budgets[heap].statistics.allocationBytes;
        }
    }

    return allocated;
}

// The upload ring's chunks of every frame slot placed in a device-local heap of `memory`.
VkDeviceSize device_local_ring_bytes(const VkPhysicalDeviceMemoryProperties& memory) {
    VkDeviceSize ring = 0;

    // Sum the upload ring's chunks over every frame slot.
    for (const auto& slot : g->frames) {
        // Each upload chunk is counted when its memory is device local.
        for (const auto& chunk : slot.chunks) {
            VmaAllocationInfo allocation{};

            vmaGetAllocationInfo(g->allocator, chunk.allocation, &allocation);
            const auto heap = memory.memoryTypes[allocation.memoryType].heapIndex;

            // Only chunks placed in a device-local heap count toward the ring.
            if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                ring += allocation.size;
            }
        }
    }

    return ring;
}

// The device-local memory and surface scratch gauges, shown by an environment flag.
void report_scratch_measures(const Measures& m) {
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;

    vmaGetMemoryProperties(g->allocator, &memory);
    stats::gauge("vk device local allocation bytes", double(device_local_bytes(*memory)));
    VkDeviceSize bulk_staging = 0;

    // Sum the bulk staging over every frame slot.
    for (const auto& slot : g->frames) {
        bulk_staging += slot.bulk_texture_staging.size;
    }

    stats::gauge("vk device local upload ring bytes", double(device_local_ring_bytes(*memory)));
    stats::gauge("vk bulk texture staging bytes", double(bulk_staging));
    stats::gauge("vk upload ring allocations", m.ring_allocations);
    stats::gauge("vk upload ring retirements", m.ring_retirements);
    stats::gauge("vk upload ring retired bytes", double(m.ring_retired_bytes));
    stats::gauge("surface scratch depth leases", m.scratch_depth_leases);
    stats::gauge("surface scratch refraction leases", m.scratch_refraction_leases);
    stats::gauge("surface scratch cross reuses", m.scratch_cross_reuses);
    stats::gauge("surface scratch overlap fallbacks", m.scratch_overlaps);
    stats::gauge("surface scratch allocations", m.scratch_allocations);
}

}  // namespace

void report_measures() {
    report_submission_measures();
    Measures& m = g->measures;

    report_draw_measures(m);
    stats::gauge("vk_pipelines_made", static_cast<double>(m.pipelines));
    stats::gauge("vk_ring_kb", static_cast<double>(m.ring_bytes) / 1024.0);
    stats::gauge("vk_flushes", static_cast<double>(m.flushes));
    stats::gauge("vk_draw_ms", m.draw_s * 1000.0);
    stats::gauge(
        "vk_draw_us_each", m.draws != 0 ? m.draw_s * 1e6 / static_cast<double>(m.draws) : 0.0
    );
    stats::gauge("vk_present_ms", m.present_s * 1000.0);
    stats::gauge("vk_wait_ms", m.wait_s * 1000.0);
    static const bool scratch_stats = env::flag(env::Var::VkSurfaceScratchStats);

    // Scratch stats show how much device-local memory is in use, set by an environment flag.
    if (scratch_stats) {
        report_scratch_measures(m);
    }

    m = Measures{};
}

SubmissionCounters submission_counters() {
    // Without a context there is nothing counted.
    if (!g) {
        return {};
    }

    auto counters = g->submission;

    counters.validation_errors = g->validation_errors.load();
    counters.pipeline_compile_s = g->pipeline_compile_s.load(std::memory_order_relaxed);
    counters.pipeline_creation_calls = g->pipeline_creation_calls.load(std::memory_order_relaxed);

    return counters;
}

void present() {
    int width = 0;
    int height = 0;

    // Without a window the size stays 0 by 0.
    if (active() && g->window != nullptr) {
        SDL_GetWindowSizeInPixels(g->window, &width, &height);
    }

    present(width, height);
}

void present(int width, int height) {
    // Without a context there is no frame to present.
    if (!active()) {
        return;
    }

    const Clock::time_point start = Clock::now();

    g->drawable_width = width;
    g->drawable_height = height;
    queue_after_previous();
    const bool shown = g->window != nullptr && width > 0 && height > 0 && present_to_screen();

    // Nothing shown, the frame's work is still submitted.
    if (!shown) {
        submit(VK_NULL_HANDLE, VK_NULL_HANDLE, false);
    }

    finish_frame_capture();
    g->measures.present_s += seconds_since(start);
    report_measures();
    publish_counters();
    advance();

    // A window of another size: the default framebuffer follows, as a GL window's does; and
    // in half floats from when HDR is shown, in 8 bits from when it no longer is.
    if (g->window != nullptr) {
        const bool want_float = g->hdr.shown != hdr::Output::Sdr;

        const bool is_float =
            g->default_colour && g->default_colour->format == VK_FORMAT_R16G16B16A16_SFLOAT;

        // A 0 size (a minimised window) keeps the framebuffer as it is.
        if (width > 0 && height > 0
            && (width != g->default_width || height != g->default_height
                || want_float != is_float)) {
            retire(std::move(g->default_colour));
            retire(std::move(g->default_depth));
            make_default_framebuffer(width, height);
            g->swapchain_stale = true;
        }
    }
}

int set_swap_interval(int interval) {
    // Without a context the interval is not applied.
    if (!active()) {
        return interval;
    }

    g->interval = interval;
    g->swapchain_stale = true;

    // Without a surface there is no present mode to choose.
    if (g->surface == VK_NULL_HANDLE) {
        return interval;
    }

    const VkPresentModeKHR mode = present_mode();

    g->shows_at_once = mode == VK_PRESENT_MODE_IMMEDIATE_KHR;

    // Adaptive sync reads as -1, a refresh per frame as 1, anything else (no wait) as 0.
    if (mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR) {
        return -1;
    }

    return mode == VK_PRESENT_MODE_FIFO_KHR ? 1 : 0;
}

bool swap_shows_at_once() {
    return active() && g->shows_at_once;
}

void set_low_latency(bool on) {
    // Nothing changes when the mode is already the one asked for.
    if (!active() || g->low_latency == on) {
        return;
    }

    g->low_latency = on;
    g->latency = {};  // the times are measured again from the first low-latency frame
    g->swapchain_stale = true;
}

namespace {

// A frame the low-latency frames' sleep is for: not one whose graphics have begun already, which
// waited for the frame before it then.
bool latency_frame() {
    return active() && g->low_latency && !g->latency.marked && g->frame_pending;
}

}  // namespace

double latency_sleep(std::chrono::steady_clock::time_point limit) {
    // The sleep is only for frames latency_frame accepts.
    if (!latency_frame()) {
        return 0.0;
    }

    const double delay = g->latency.sleep.delay();
    const Clock::time_point start = Clock::now();

    const Clock::time_point until = std::min(
        limit,
        start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(delay))
    );

    // No delay left, or a limit already past, means no sleep.
    if (delay <= 0.0 || until <= start) {
        return 0.0;
    }

    const stats::Scope sleep("latency sleep");

    precise_wait::until(until);

    return seconds_since(start);
}

void latency_begin(double slept) {
    // The frame's start is noted only for frames latency_frame accepts.
    if (!latency_frame()) {
        return;
    }

    g->latency.began = Clock::now();
    g->latency.marked = true;
    g->latency.slept = slept;
    g->latency.waited = g->measures.wait_s;
}

const std::string& device_name() {
    static const std::string none;

    return g != nullptr ? g->device_name : none;
}

const std::string& driver_version() {
    static const std::string none;

    return g != nullptr ? g->driver_version : none;
}

const std::string& api_version() {
    static const std::string none;

    return g != nullptr ? g->api_version : none;
}

bool software() {
    return g != nullptr && g->software;
}

bool tile_based() {
    return g != nullptr && g->tile_based;
}

std::uint32_t vendor_id() {
    return g != nullptr ? g->properties.vendorID : 0;
}

bool split_pass_timing() {
    return g != nullptr && g->split_pass_timing;
}

}  // namespace openrac::vkgl
