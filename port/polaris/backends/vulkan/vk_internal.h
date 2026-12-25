// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Vulkan backend's shared declarations, for its own files only (CODING_CONVENTIONS.md 9.1):
// the one Context `g` the vk_*.cpp files all work on, and the functions each file offers the others,
// grouped by the file that defines them. Its objects are in vk_objects.h, its pipelines' keys in
// vk_pipeline_keys.h. vk.h says how the interface's model becomes Vulkan's; vk.cpp says how a frame
// is recorded.

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <volk.h>

#include <SDL3/SDL.h>

#include "common/joining_thread.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/cache/pipeline_cache_file.h"
#include "polaris/backends/vulkan/cache/spirv_cache_file.h"
#include "polaris/backends/vulkan/commands/native_command_encoder.h"
#include "polaris/backends/vulkan/context/driver_quirks.h"
#include "polaris/backends/vulkan/diagnostics/frame_capture_internal.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/presentation/latency_sleep.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_objects.h"
#include "polaris/backends/vulkan/vk_pipeline_keys.h"
#include "polaris/core/gpu_draw.h"
#include "polaris/core/graph/submission.h"
#include "polaris/gpu/format.h"

namespace openrac::vk::detail {

// The GPU breadcrumbs (gpu_breadcrumbs.cpp): a ring of markers recorded into the command buffers,
// with NVIDIA checkpoints or AMD buffer markers, read back to report where a lost device was.
// Made by setup_gpu_breadcrumbs and owned by the Context; `mutex` guards the markers.
struct GpuBreadcrumbs {
    // One marker: what the report names it by.
    struct Marker {
        std::uint32_t id = 0;         // Its ID, never 0 (0 is a free slot).
        std::uint64_t recording = 0;  // The recording it was recorded in.
        std::string_view buffer;      // The command buffer: upload, main, present or other.
        bool end = false;             // True for the end of a pass, false for its start.
        std::array<char, 96> pass{};  // The pass's name, cut to fit and ended with a zero.
    };

    std::mutex mutex;                    // Guards the markers.
    std::array<Marker, 1024> markers{};  // The ring; a marker's slot is its ID modulo the size.
    std::uint32_t next = 0;              // The last ID given.
    // AMD's marker buffer, one word per slot, and the host's view of it; null on NVIDIA.
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    const volatile std::uint32_t* mapped = nullptr;
    bool nvidia = false;  // True for NVIDIA checkpoints, false for AMD buffer markers.
};

// All of the backend's state, one of it while the backend is open (`g`).
struct Context {
    GpuEngine gpu;  // The GPU-driven engine.
    // The native material path: whether the device can bind its textures bindlessly, the texture
    // slots one page has, its set layout, and its counts.
    bool bindless_supported = false;
    unsigned material_texture_capacity = 0;
    VkDescriptorSetLayout material_layout = VK_NULL_HANDLE;
    std::uint64_t material_draws = 0, material_records = 0, material_textures = 0;
    bool open = false;  // True once open() has finished.

    // The shadow depth composition pass (depth_combine.cpp), made on first use.
    struct DepthCombine {
        VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    } depth_combine;

    // The colour transform pass (colour_transform.cpp): one shader source per context, made on
    // first use; `failed` stops further tries after one fails.
    struct ColourTransform {
        VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::string source;
        bool failed = false;
    } colour_transform;

    // HDR output (hdr_output.cpp): what the frontend asked, what the swapchain was made for, the
    // extensions that allow it, and the encode pass with its views of the swapchain's images.
    struct Hdr {
        HdrRequest asked;                         // What set_hdr asked for last.
        hdr::Output shown = hdr::Output::Sdr;     // What the screen is sent now.
        hdr::Output made_for = hdr::Output::Sdr;  // the asked of the swapchain
        bool offered = false;        // The surface offers an HDR colour space (choose_hdr_format).
        bool colour_spaces = false;  // VK_EXT_swapchain_colorspace on the instance
        bool metadata = false;       // VK_EXT_hdr_metadata on the device
        // The encode pass's layouts and pipeline, and the output it was made for.
        VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        hdr::Output pipeline_for = hdr::Output::Sdr;
        bool pipeline_float = false;  // the pipeline writes `through_float`'s half floats
        bool failed = false;          // The encode pass could not be made; release_hdr clears it.
        std::vector<VkImageView> views;  // per swapchain image, while HDR is shown
        // The swapchain's images can be storage images (else the pass writes `staging`, copied).
        bool direct = true;
        // The screen's format can't be a storage image at all: the pass writes half floats into
        // `staging`, blitted into the screen (the blit converts the format).
        bool through_float = false;
        ImagePtr staging;
    } hdr;

    SurfaceBatch* surface_batch = nullptr;  // Borrows the current stack-owned preparation scope.
    FrameCapture
        frame_capture;  // Optional frame-wide declarations, owned by this graphics context.
    Measures measures;
    SubmissionCounters submission, reported_submission;
    SubmissionCounters published;  // The render counters as the last frame's gauges left them.
    // This frame's pass ends and full-screen copies by section ("vk_pass_end copy in hud"), while
    // measuring; kept at 0 between frames so that each frame shows each one.
    std::unordered_map<std::string, double> where;
    std::string where_key;
    // The frames_presented at which begin_pipeline_warmup's warm-up ends; never, until it is
    // called.
    std::uint64_t warmup_end = UINT64_MAX;
    SDL_Window* window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    // The Vulkan version the renderer uses on the device: 1.1 to 1.3, major and minor only
    // (1.3: tier T2; below: tier T1).
    std::uint32_t vulkan_version = 0;
    bool dynamic_rendering = true;    // Else render pass objects stand in (render_passes.h).
    bool depth_resolve = true;        // A pass can resolve depth; else no multisampling.
    bool resolves_one_aspect = true;  // It can resolve depth without stencil, and the reverse.
    std::uint32_t timestamp_bits = 0;
    VkPhysicalDeviceFeatures features{};
    bool astc_hdr = false;                 // Enabled Vulkan 1.3 HDR ASTC sampling.
    bool synchronization2 = false;         // Enabled per-barrier Vulkan stage masks.
    bool subgroup_extended_types = false;  // Subgroup operations on 16-bit values, enabled.
    bool shader_float16 = false;           // Enabled arithmetic, not 16-bit storage support.
    DriverQuirks quirks;                   // What this device's driver needs done differently.
    bool split_pass_timing = false;  // OPENRAC_GPU_PASS_TIMING: timed sections end their pass.
    // Pass sampling (stats::pass_sampling): the last frame asked about, whether it is split, and
    // the frames with timed sections counted so far.
    std::uint64_t split_serial = ~0ull;
    bool split_now = false;
    std::uint64_t timed_frames = 0;
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkQueue queue = VK_NULL_HANDLE;
#ifdef OPENRAC_TRACY
    void* tracy_state = nullptr;
#endif
    bool test_program_borrow = false;  // Retain-only oracles create fresh driver objects.
    bool test_program_reuse = false;   // Explicitly enabled only by rendering tests.
    // The game's (vk::keep_programs, vk-program-keep): a deleted program's objects wait in
    // test_programs for the next link of the same shaders, oldest first.
    bool keep_programs = false;
    std::vector<Program> test_programs;  // Retained immutable objects, without uniform state.
    std::atomic_uint64_t validation_errors = 0;
    bool device_fault_enabled = false;
    std::unique_ptr<GpuBreadcrumbs> gpu_breadcrumbs;
    std::atomic_flag device_fault_reported = ATOMIC_FLAG_INIT;
    std::atomic<double> pipeline_compile_s = 0.0;      // Shared with the pipeline prewarm worker.
    std::atomic_uint64_t pipeline_creation_calls = 0;  // Every timed driver creation attempt.
    VmaAllocator allocator = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchain_extent{};
    // Borderless only (Windows): VK_KHR_get_surface_capabilities2 on the instance and
    // VK_EXT_full_screen_exclusive on the device, so the swapchain can tell the driver never to
    // take the display for itself when the window covers it.
    bool surface_capabilities2 = false;
    bool no_exclusive_full_screen = false;
    std::vector<VkImage> swapchain_images;
    std::vector<VkSemaphore> rendered;  // per swapchain image
    bool swapchain_stale = false;
    int drawable_width = 0, drawable_height = 0;
    // The window's surface went with the app to the background (Android lets go of its window
    // there): a new one is made from the window SDL holds before the next frame is shown.
    std::atomic<bool> surface_lost{false};
    int interval = 1;  // -1 adaptive, 0 immediate, 1 vsync
    // The present mode shows each image at once (immediate), not at the next refresh (mailbox,
    // FIFO latest ready, FIFO): what swap_shows_at_once answers.
    bool shows_at_once = false;
    // The player's low-latency frames (set_low_latency): the fewest swapchain images the display
    // lets frames come at its rate with (swapchain_images.h), and one frame at a time on the GPU.
    bool low_latency = false;

    // Their sleep (latency_sleep): the times it is worked out from, and the frame being drawn's
    // beginning. `marked`: the frontend said when this frame began (latency_begin), so that its
    // wait for the frame before it is left to its queueing (present) instead of its first graphics
    // call (prepare_frame); `deferred`: prepare_frame left it so. `slept`: what it slept before it
    // began; `waited`: Measures::wait_s then, the waits before it that are not its own.
    struct Latency {
        LatencySleep sleep;         // The sleep's model.
        Clock::time_point began{};  // When the frame being drawn began.
        bool marked = false;
        bool deferred = false;
        double slept = 0.0;
        double waited = 0.0;
    } latency;

    VkFormat depth_format = VK_FORMAT_UNDEFINED;  // The depth and stencil format targets use.
    // Depth32FloatStencil8's: D32_SFLOAT_S8_UINT where the device has it, else depth_format.
    VkFormat float_depth_format = VK_FORMAT_UNDEFINED;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    StaticMemory static_memory;  // Where a static buffer's own copy goes (vk_resources.cpp).
    // The presentation extensions (R-09): what Config allowed, what the device was given, and
    // the presents counted and seen finished since the swapchain was made.
    bool allow_present_id = true;
    bool allow_gpu_breadcrumbs = true;     // Config::gpu_breadcrumbs.
    bool compile_missing_shaders = false;  // Config::compile_missing_shaders.
    // The keys of shaders missing from the package, each reported once.
    std::unordered_set<std::uint64_t> missing_shader_keys;
    bool allow_present_wait = true;
    bool allow_latest_ready = true;
    // Config::setup: who makes the instance and the device (an outside owner shares them).
    Config::DeviceSetup setup;
    bool present_id_enabled = false;
    bool present_wait_enabled = false;
    bool latest_ready_enabled = false;
    std::uint64_t present_serial = 0;  // The id of the last present given one; 0 for none yet.
    PresentTiming present_seen;        // The last present seen finished, if any.
    double acquire_wait_s = 0.0;       // This frame's wait in vkAcquireNextImageKHR.

    std::array<Frame, kFrames> frames;
    int frame = 0;
    bool frame_pending = false;     // Selected slot has not yet been reclaimed for recording.
    std::uint64_t frame_count = 1;  // frames selected
    std::uint64_t recording = 1;    // command buffers begun (a flush begins new ones)
    std::uint64_t last_submitted_recording = 0;
    bool upload_used = false;
    bool bulk_texture_upload = false;

    // The default framebuffer's images and size.
    ImagePtr default_colour, default_depth;
    bool default_depth_detached = false;  // default_framebuffer_depth(false): passes leave it out
    int default_width = 0, default_height = 0;

    bool rendering = false;  // True while `main` is inside a render pass.
    // GPU writes into buffers recorded so far (note_buffer_write), and the count at which a
    // barrier last made them all visible to later reads. While the
    // two are equal a graph's read-only buffer import needs no barrier of its own, so the pass
    // that reads it goes on in the open render pass.
    std::uint64_t buffer_writes = 1;
    std::uint64_t buffer_writes_visible = 0;
    Target rendering_target;       // The target of the open render pass.
    OpenPass pass;                 // The pass `main` renders in, while `rendering`.
    PendingPresent present_copy;   // The copy to the default framebuffer that waits, if any.
    bool poison_discards = false;  // test_poison_discards (vk.h): discarded data made garbage.
    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    RecordedState recorded;  // What the main command buffer holds of a draw's state (R-03).

    State state;              // The state.
    Names<Texture> textures;  // The textures by name.
    Names<Buffer> buffers;    // The buffers by name.
    // Native allocations made for buffers, with whether they can be GPU-written.
    std::unordered_map<VkBuffer, bool> owned_buffer_writable;
    // The read visibility of imported buffers in this recording, by buffer.
    std::unordered_map<VkBuffer, BufferReadVisibility> buffer_visibility;
    Names<VertexArray> vertex_arrays;  // The vertex arrays by name.
    MeshInputs mesh_inputs;            // What the arrays of GPU-driven draws read.
    // Internal fullscreen copy resources live in the ordinary owned program and texture tables.
    unsigned multisample_blit_program = 0;
    unsigned multisample_blit_texture = 0;
    Names<Framebuffer> framebuffers;  // The framebuffers by name.
    // The surface batch's depth and refraction targets, and the batch that holds them now.
    unsigned surface_depth_framebuffer = 0, surface_depth_texture = 0;
    unsigned surface_refraction_colour = 0;
    bool surface_depth_last_refraction = false;
    SurfaceBatch* surface_depth_owner = nullptr;
    Names<Renderbuffer> renderbuffers;  // The renderbuffers by name.
    Names<SamplerParams> samplers;      // The sampler objects by name.
    // The samplers of polaris/gpu's draws by their settings (gpu_resources.cpp); 0 until used.
    std::array<unsigned, 32> gpu_samplers{};
    Names<Shader> shaders;             // The shaders by name.
    Names<Program> programs;           // The programs by name.
    std::uint64_t program_serial = 0;  // The last Program::serial given out.

    PipelineTable pipelines;                // Every graphics pipeline, by key (pipeline_for).
    PipelineManifest manifest;              // The keys to make ahead, by program identity (R-10).
    PipelinePrewarm prewarm;                // The workers that make them (R-10).
    PipelineLibraries libraries;            // Parts linked at a draw (vk-pipeline-library).
    JoiningThread cache_saver;              // A save of the caches on its own thread, if any.
    std::atomic<bool> cache_saving{false};  // The saver is still writing.
    // The manifest's keys added and the clock at the last save, for save_pipeline_caches_soon.
    std::uint64_t saved_keys = 0;
    Clock::time_point saved_at{};
    SpirvCache spirv_cache;          // What glslang made, kept between runs (R-12).
    PersistentSets persistent_sets;  // Descriptor sets kept across frames (R-14).
    std::uint64_t image_serial = 0;  // The last Image::serial given out.
    DrawScratch scratch;             // The draw's temporaries, kept for their capacity (R-04).
    std::vector<std::pair<std::uint64_t, VkSampler>> vk_samplers;  // by a packed key

    // The samplers asked for last, by their parameters: most draws ask for one of a few.
    struct SamplerHit {
        SamplerParams params;                // The parameters asked for.
        bool integer = false;                // True for an integer texture's sampler.
        VkSampler sampler = VK_NULL_HANDLE;  // The sampler made for them.
    };

    std::array<SamplerHit, 4> sampler_hits{};  // The last few, replaced in turn.
    std::size_t sampler_hit_next = 0;          // The entry replaced next.

    ImagePtr dummy_image;                    // The 1 by 1 image bound where nothing else is.
    VkBuffer dummy_buffer = VK_NULL_HANDLE;  // zeros, and the default attributes' (0, 0, 0, 1)
    VmaAllocation dummy_allocation = nullptr;
    VkBufferView dummy_views[4] = {};  // R32UI, RGBA32UI, RGBA32F, RGBA32I

    // The device's names for the log (describe_device).
    std::string device_name, driver_version, api_version;
    bool software = false;                  // The device is a CPU.
    bool viewport_index_supported = false;  // The vertex stage can pick a viewport.
    // VK_EXT/KHR_load_store_op_none: an attachment a pass leaves alone is neither loaded nor
    // stored (attachment-untouched).
    bool load_store_none = false;
    // VK_KHR_pipeline_executable_properties under OPENRAC_VK_PIPELINE_STATS: each new graphics
    // or compute pipeline logs the driver's statistics of its shaders (log_executable_statistics).
    bool pipeline_stats = false;
    // The mip bias set_texture_lod_bias gives mipmapped textures while an upscaler draws the world.
    float texture_lod_bias = 0.0f;
    // The device takes cull, front face, depth and stencil state as dynamic state (Vulkan 1.3's
    // core extended dynamic state), so pipelines need not bake them (R-11).
    bool extended_dynamic_state = false;
    std::vector<std::array<int, 4>> indexed_viewports;  // The rectangles indexed_viewports set.
    Refusal refused = Refusal::None;                    // The first refusal since a test asked.
};

// The backend's state: made by open() and destroyed by close() (vk.cpp), null while closed.
// The thread that draws uses it; on_event, from SDL's event thread, only sets `surface_lost`.
// NOLINTNEXTLINE(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables): the open context, shared by every file of the backend; its move to a state object is P3-03
extern Context* g;

// Measures only the driver's pipeline creation call; worker durations may overlap host work.
template <typename Create>
VkResult timed_pipeline_creation(Create&& create) {
    const auto start = Clock::now();
    const VkResult result = std::forward<Create>(create)();

    g->pipeline_compile_s.fetch_add(seconds_since(start), std::memory_order_relaxed);
    g->pipeline_creation_calls.fetch_add(1, std::memory_order_relaxed);

    return result;
}

// Whether the game keeps deleted programs' objects now (vk::keep_programs and vk-program-keep).
bool keeps_programs();
// Borrows exactly matching immutable driver objects from the retention pool (a test's, or the
// game's kept programs).
bool reuse_test_program(Program& program);
// Retains a linked program's driver objects without retaining its uniform or descriptor state.
bool retain_test_program(Program& program);
// Releases all retained objects with retention disabled, before device teardown.
void clear_test_programs();
// Destroys a program's driver objects, its pipelines and their parts once the frames that may
// draw with them are done. For release_program, and for a retained program pushed out of the pool.
void destroy_program(Program& p);

// Releases the optional depth-composition pipeline after device idle at context teardown.
void release_depth_combine();
// Releases the colour transform's pipeline objects at context teardown.
void release_colour_transform();

// ---- hdr_output.cpp ----

// The surface format for the swapchain, HDR when asked and the surface allows it; sets
// g->hdr.offered and made_for.
VkSurfaceFormatKHR choose_hdr_format(
    std::span<const VkSurfaceFormatKHR> formats, const VkSurfaceCapabilitiesKHR& caps
);
// After a swapchain was made with `format`: the encode pass's views and the screen's metadata.
void hdr_swapchain_made(const VkSurfaceFormatKHR& format);
// The views let go (before the swapchain they view goes), and everything at close.
void release_hdr_views();
// Releases the HDR views and the encode pipeline, and clears the failed flag.
void release_hdr();
// Records the encode of the default framebuffer into swapchain image `index` (UNDEFINED to
// PRESENT_SRC). False when it cannot, the image then left in TRANSFER_DST for the SDR copy the
// caller makes instead.
bool hdr_encode_into(VkCommandBuffer cmd, std::uint32_t index);

// Notes why something asked for is not done, for the tests; the first reason is kept.
inline void refuse(Refusal why) {
    // Nothing was refused since a test asked last.
    if (g->refused == Refusal::None) {
        g->refused = why;
    }
}

// True when `result` is VK_SUCCESS; otherwise logs that `what` failed and returns false.
bool check(VkResult result, const char* what);
// Writes `message` to the verbose log and to the crash report's Vulkan notes.
void diagnostic(std::string_view message);
// Sets up GPU breadcrumbs where the device offers NVIDIA checkpoints or AMD buffer markers,
// unless the renderer turned them off.
void setup_gpu_breadcrumbs();
// Records into `command` a marker for the start or `end` of `pass`. Needs setup_gpu_breadcrumbs
// to have made the breadcrumbs.
void record_gpu_breadcrumb(VkCommandBuffer command, std::string_view pass, bool end);
// Writes to the diagnostics what the breadcrumbs say the GPU reached, for a lost device.
void report_gpu_breadcrumbs();

// Stops recording on a failed Vulkan operation; the owning frame boundary reports the exception.
void require_success(VkResult result, const char* operation);

// Whether a 2D extent fits this device, before allocation or upload-size arithmetic.
bool image_extent_valid(int width, int height);

// Reclaims the selected slot before its first resource or command-buffer use.
void prepare_frame();
// Low-latency frames, as the frame is queued (present): the wait for the frame before it that
// prepare_frame left (Latency::deferred), and the frame's times for the sleep before the next.
void queue_after_previous();

// The frame slot being recorded; its first use may wait for the previous GPU submission.
inline Frame& frame() {
    // The slot is reclaimed lazily, on the frame's first use of it.
    if (g->frame_pending) {
        prepare_frame();
    }

    return g->frames[static_cast<std::size_t>(g->frame)];
}

// ---- The render counters (SubmissionCounters, docs/port/RENDER_PERF.md) ----
//
// Hot path: each is an add or two on `g->submission`, with no clock, no allocation and no test of
// stats::enabled(), so a draw may call them as often as it records. present() publishes the totals
// once per frame (publish_counters, vk_present.cpp), the one place that tests stats::enabled().

// Counts `count` recorded commands of `kind`.
inline void count_command(Command kind, std::uint64_t count = 1) {
    g->submission.commands[static_cast<std::size_t>(kind)] += count;
}

// Counts `event` in the section open now, as a gauge of this frame (published by present).
void count_where(std::string_view event, std::string_view suffix = {});

// Counts one vkCmdPipelineBarrier that waits on `source` stages for `destination` stages; `site`
// names the code that recorded it.
inline void count_barrier(
    VkPipelineStageFlags source, VkPipelineStageFlags destination, std::string_view site = "graph"
) {
    count_command(Command::Barrier);
    ++g->submission.barriers;

    // A barrier on every stage, which waits for more than the work it orders needs: counted by
    // where it was recorded too (vk_barrier_all <site> in <section>).
    if (((source | destination) & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) != 0) {
        ++g->submission.barriers_all_commands;

        // Where it happened is counted only with stats on, since that builds a string key.
        if (stats::enabled()) {
            count_where("vk_barrier_all ", site);
        }
    }
}

// Counts one copy, blit or resolve into a region `width` by `height` texels: a full-screen copy
// as well when that is the default framebuffer's size or the screen's.
inline void count_copy(std::uint32_t width, std::uint32_t height) {
    count_command(Command::Copy);
    const bool frame_sized = static_cast<int>(width) == g->default_width
                             && static_cast<int>(height) == g->default_height;
    const bool screen_sized =
        width == g->swapchain_extent.width && height == g->swapchain_extent.height;

    // The whole picture read and written again, the costliest copy on a tiled GPU.
    if (frame_sized || screen_sized) {
        ++g->submission.fullscreen_copies;

        // Where it happened is counted only with stats on, since that builds a string key.
        if (stats::enabled()) {
            count_where("vk_fullscreen_copy");
        }
    }
}

// Counts the beginning of one render pass (vkCmdBeginRendering); its end is a count_command.
inline void count_render_pass() {
    count_command(Command::RenderPass);
    ++g->submission.render_passes;
}

// Logs the driver's statistics of each shader of `pipeline`, one line each after `what`
// (OPENRAC_VK_PIPELINE_STATS; vk_pipelines.cpp).
void log_executable_statistics(VkPipeline pipeline, std::string_view what);

// Counts a graphics or compute pipeline made now, after the warm-up as well when it has passed.
inline void count_pipeline() {
    ++g->submission.pipelines_created;

    // Made once the warm-up begin_pipeline_warmup started was over: a hitch a warm cache avoids.
    if (g->submission.frames_presented >= g->warmup_end) {
        ++g->submission.pipelines_created_after_warmup;
    }
}

// Counts what one attachment of a pass moves between memory and the GPU: `image`'s texel bytes
// over `area` and its samples, read in when `load` and written back when `store`. Defined in
// vk_commands.cpp, beside the passes it counts.
void count_attachment(const Image& image, VkExtent2D area, bool load, bool store);

// ---- Types the files hand each other ----

// A piece of a frame's ring: the buffer, the offset into it, and where the host writes it.
struct Slice {
    VkBuffer buffer = VK_NULL_HANDLE;  // The buffer.
    VkDeviceSize offset = 0;           // Where the piece starts in it.
    std::uint8_t* data = nullptr;      // Where the host writes the piece.
    VkDeviceSize size = 0;  // Exact initialized upload interval retained by graph declarations.
};

// A format as Vulkan has it: the format, its aspect, the bytes of one texel.
struct Format {
    VkFormat vk = VK_FORMAT_UNDEFINED;                      // The Vulkan format.
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;  // Its aspects.
    int bytes = 4;                                          // a texel's
};

inline constexpr VkDeviceSize kDefaultFloat = 256;    // in the dummy buffer: (0, 0, 0, 1) as floats
inline constexpr VkDeviceSize kDefaultInteger = 272;  // and as integers

// ---- Defined in vk_commands.cpp ----

// Records the indirect draws merged so far (GpuEngine::pending_*) into `main` as one call;
// nothing when none wait. Called before anything that must come after them.
void gpu_flush_draws();

// Runs `f` when this frame slot's fence has signalled (run_deferred): for destroying what this
// frame's commands may still use.
void defer(std::function<void()> f);

// Destroys the image's views and the image now and leaves `image` empty. Only for an image no
// submitted command still uses; retire is for the others.
void destroy_image_now(Image& image);

// Drops a reference to an image at the end of the frame: what this frame recorded may use it.
void retire(ImagePtr image);

// What ends a render pass before the frame does: a pass on another target, a copy or upload into
// an image (cmd_for), a draw that samples an image a pass wrote, a compute dispatch, a memory
// barrier, a submit (a read-back, the frame's end), the present. Counted by the frame's section
// while measuring (vk_pass_end gauges), so a capture says which part of the frame splits it: on a
// tiled GPU each split stores the attachments and the next pass loads them again.
enum class PassEnd : std::uint8_t {
    Target,
    Copy,
    Sample,
    Compute,
    Barrier,
    Submit,
    Present,
    Timing,  // split pass timing (split_pass_timing, pass sampling)
    Graph,   // a graph pass that could not go on in the open pass (GraphExecution enter)
    Import,  // a graph import of an attachment of the open pass (end_rendering_for)
    Replay,  // a prepared raster node exchanging its targets (PreparedRaster)
    Other
};

// Flushes the merged draws and ends the rendering pass `main` is in, if any, forgetting the
// bound pipeline; `why` is counted when a pass was open.
void end_rendering(PassEnd why = PassEnd::Other);

// A GPU write into a buffer is being recorded: a compute dispatch, a staged copy, a graph pass that
// writes one. Host writes (the ring, mapped buffers) need no barrier and are not counted.
inline void note_buffer_write() {
    ++g->buffer_writes;
}

// Whether every GPU buffer write recorded so far is visible to shader, vertex, indirect and
// transfer reads without another barrier.
inline bool buffer_writes_visible() {
    return g->buffer_writes_visible == g->buffer_writes;
}

// The memory barrier that makes every GPU buffer write so far visible to those reads, with the
// stages it waits on and for. A caller that records it with its own barriers in one command
// calls note_buffer_writes_visible after.
struct BufferWritesBarrier {
    VkMemoryBarrier memory;            // The barrier.
    VkPipelineStageFlags source;       // The stages it waits on.
    VkPipelineStageFlags destination;  // The stages that wait for it.
};

// Returns the barrier that makes every GPU buffer write so far visible.
BufferWritesBarrier buffer_writes_barrier();

// Notes that every GPU buffer write so far is visible, after the caller recorded the barrier.
inline void note_buffer_writes_visible() {
    g->buffer_writes_visible = g->buffer_writes;
}

// Ends the open pass only when `image` is one of its attachments, whose layout and contents are
// settled as the pass ends. Any other image is untouched by it: the pass goes on.
void end_rendering_for(const Image* image);

// The command buffer for an operation on `image`, outside any drawing: `upload` while this
// recording has not used it in `main` (it then runs before everything `main` does), else `main`.
VkCommandBuffer cmd_for(Image* image, bool force_main = false);

// Records into `cmd` a barrier that moves the whole image from its last layout to `to`, and
// notes `to` in `image`. It waits on all stages and all memory: correct, not narrow.
void barrier(VkCommandBuffer cmd, Image& image, VkImageLayout to);

// What framebuffer `name` draws into (0: the default framebuffer), with its size and samples.
Target target_of(unsigned name);

// Begins rendering into `t`, keeping its contents, unless `main` already renders into it.
void ensure_rendering(const Target& t, bool draw = true);

// Adds `rect`, clipped to `t`, to what the open pass touched (pass-render-area).
void touch_area(const Target& t, const VkRect2D& rect);

// The part of `t` drawing may touch: the scissor box clamped to `t`, or all of `t` without the
// scissor test.
VkRect2D scissor_rect(const Target& t);

// drop() carried out on `t`: `colour` and the depth image's `depth` aspects are
// let go. In the pass that renders into them, they are not stored at its end unless a draw or a
// clear comes first; otherwise the next pass on them does not load them.
void discard_attachments(const Target& t, bool colour, VkImageAspectFlags depth);

// Ends the open pass without recording it when it is a pass into the default framebuffer that
// only clears its colour and holds nothing yet; true then, with that colour in `clear`.
bool drop_clear_pass(VkClearColorValue& clear);

// Clears the pictures of the aspects in `what` that the write masks leave writable, inside the scissor
// box. A clear of the whole target becomes the load operation of the rendering pass it begins.
void clear(VkImageAspectFlags what);

// ---- Defined in vk_upload_ring.cpp ----

// Takes `size` bytes (at least 4) of this frame's ring, aligned for any use, adding a chunk
// when the ones there are full. An empty Slice when no chunk can be made.
Slice ring(VkDeviceSize size);

// Takes `size` bytes for a texture upload: from the frame slot's staging buffer when it has room,
// else from the ring. In a BulkTextureUpload batch a full buffer is waited on and reused. Throws
// std::runtime_error when a batch needs the staging buffer and it cannot be made.
Slice texture_staging(VkDeviceSize size);

// Copies `size` bytes of compressed texture blocks to texture staging and returns where.
Slice stage_compressed_pixels(const void* pixels, VkDeviceSize size);

// Frees the frame slot's texture staging buffer. Only after its fence, or at teardown.
void release_bulk_texture_staging(Frame& frame);

// Takes `size` bytes of the ring (ring) and copies `data` into them, when `data` is not null.
Slice ring_copy(const void* data, VkDeviceSize size);

// This frame's `upload` command buffer, marked used so that it is submitted.
VkCommandBuffer upload_cmd();

// True unless OPENRAC_VK_RING_TRIM_OFF is set.
bool ring_trim_enabled();

// Gives the frame slot its first ring chunk of kChunk bytes and its texture staging buffer. False
// when the chunk cannot be made; a slot without the staging buffer copies textures through the
// ring.
bool reserve_upload_ring(Frame& frame);

// Rewinds the frame slot's ring and texture staging buffer for reuse.
void reset_upload_ring(Frame& frame);

// ---- Defined in vk_submit.cpp ----

// Begins this frame's two command buffers afresh, empties its GPU-driven and material pages,
// resets its timestamp queries when unused, and counts a new recording.
void begin_buffers();

// Native timestamp pairs back the existing non-nesting stats::Scope API.
// Read only after the frame-slot fence signals; profiling never waits on a
// query or adds per-pass submissions. Slots also survive readback flushes.
bool timing_begin(std::uint64_t serial, int section);

// Ends the GPU timing section timing_begin opened (and its debug label with
// OPENRAC_GPU_MARKERS). Handed to stats::set_gpu_hooks by open().
void timing_end();

// Hands frame slot `f`'s finished timing sections and GPU-driven counters to common/stats.h.
// Its fence must have signalled.
void timing_results(Frame& f);

// Ends both command buffers and submits them, `upload` first; `wait` waits for them to finish
// (a read of pixels, finish()), and the next ones are begun. With `present` (present_cmd), that
// buffer is ended and goes in a second batch of the same submit, which alone waits for
// `wait_semaphore`, at the transfer stage; otherwise the one batch waits for it at every stage.
void submit(
    VkSemaphore wait_semaphore,
    VkSemaphore signal,
    bool wait,
    VkCommandBuffer present = nullptr,
    const std::optional<renderer::graph::PresentImage>& presentation = std::nullopt
);

// The frame slot's command buffer for the copy to the screen, begun (vk-tight-sync), or null when
// none can be made. Submitted by submit() after the frame's two.
VkCommandBuffer present_cmd();

// Submits what is recorded and waits for the GPU to finish it (a read of pixels, finish()).
void flush_and_wait();

// ---- Defined in objects.cpp ----

// The most samples both colour and depth attachments allow.
int max_samples(const VkPhysicalDeviceLimits& l);

// The highest count, up to `wanted`, that both colour and depth attachments allow.
int samples_for(const VkPhysicalDeviceLimits& l, int wanted);

// Whether every picture of `framebuffer`, whose images are `images`, has memory, there is at least
// one, and they have as many samples.
bool complete(const Framebuffer& framebuffer, const Target& images);

// Drops framebuffer `name`. Where it was bound, the window is.
void drop_framebuffer(unsigned name);

// How a read's texels lie in the image and in the caller's memory.
struct ReadLayout {
    bool half = false;          // The image is half float RGBA.
    bool floats = false;        // The caller asked for floats.
    std::size_t texel = 4;      // A texel's bytes in the image.
    std::size_t out_texel = 4;  // A texel's bytes in the caller's memory.
    std::size_t pitch = 0;      // A row's bytes in the caller's memory; 0 when they touch.
};

// Reads `area` (x, y, width, height) of the colour of framebuffer `from` into `pixels`, RGBA, and
// waits for it. `layout` says whether as floats, and the pitch. False when it cannot.
bool read_area(unsigned from, const std::array<int, 4>& area, ReadLayout layout, void* pixels);

// Copies the lower left `width` x `height` pixels of framebuffer `from`'s colour into `texture`.
void copy_to_texture(unsigned from, const Texture& texture, int width, int height);

// Copies the pictures of the aspects in `what` from framebuffer `source` into `place`. `rects` holds the
// corners of the part read, then of the part written; a stretched colour is sampled with `filter`.
void copy_pictures(
    unsigned source,
    unsigned place,
    const std::array<int, 8>& rects,
    VkImageAspectFlags what,
    VkFilter filter
);

// ---- Defined in vk_resources.cpp ----

// The Vulkan format, aspect and texel size for `format`; none where the device lacks it.
Format format_of(renderer::gpu::Format format);

// True for the depth formats that have a stencil part.
bool has_stencil(VkFormat f);

// The bytes one texel of `f` takes, for the attachment counters (count_attachment); 4 for a
// format the backend does not make, which is only the screen's.
int texel_bytes(VkFormat f);

// Makes a 2D image of `levels` levels and `samples` samples that can be copied to and from,
// sampled when single-sampled, and drawn into when the format allows. Null when Vulkan fails
// (logged). The image goes with its last owner.
ImagePtr make_image(
    const Format& format,
    int width,
    int height,
    int levels,
    VkSampleCountFlagBits samples,
    VkImageUsageFlags extra_usage = 0,
    unsigned layers = 1
);

// The view of level 0 that draws into the image, made the first time it is asked for.
VkImageView attachment_view(Image& image);

// For sampling: levels base..top; a depth image's depth.
VkImageView sample_view(Image& image, int base, int top);

// Pixels as an image of format `to` keeps them, rows tightly packed, into the ring.
Slice stage_pixels(const Format& to, int width, int height, const void* pixels);

// Records into `cmd` a copy of the staged pixels `from` into the `width` by `height` rectangle
// at (`x`, `y`) of level `level`, moving the image to TRANSFER_DST_OPTIMAL first.
void copy_to_image(
    VkCommandBuffer cmd,
    Image& image,
    const Slice& from,
    int level,
    int x,
    int y,
    int width,
    int height
);

// The image again with a whole mip chain, level 0 copied over: for a texture that is given a
// level past its first, or mipmaps.
ImagePtr with_chain(const ImagePtr& old);

// Fills each level past the first with a blit of the level above.
void generate_mipmaps(Image& image);

// The sampler for `p`, made once and kept under a packed key. An `integer`
// texture is sampled with nearest filtering only.
VkSampler sampler_for(const SamplerParams& p, bool integer);

// The first 256 bytes of the dummy buffer (zeros): what a draw binds where no buffer is.
BufferRef dummy_buffer_ref();

// Where buffer `b`'s current data is on the GPU: its own copy once it has stayed the same for
// a few frames (or at once for GPU-written storage, and for a static buffer of 64 KiB or more
// under static-buffers-device-local), else a copy in this frame's ring made once per version.
// With `persistent` false only storage gets its own copy. The dummy buffer when `b` is empty.
BufferRef resolve(Buffer& b, bool persistent = true);

// Buffer `b`'s bytes on the CPU: its mirror, read back from its own copy first when it was let
// go, and kept from then on. The read-back of device-only memory submits a command buffer of its
// own and waits for it, leaving the frame's recording as it is.
const std::vector<std::uint8_t>& buffer_bytes(Buffer& b);

// Drops the texel views made of `b`, destroyed once the frame is done with them (defer).
void forget_views(Buffer& b);

// A texel view of buffer `name` as `format`, kept for this frame; `fallback` when the buffer is
// missing or too small.
VkBufferView texel_view(unsigned name, VkFormat format, VkBufferView fallback);

// ---- Defined in vk_pipelines.cpp: the fixed state (R-11) ----

// Returns whether pipelines take the cull, front face, depth and stencil state as dynamic state:
// the device has extended dynamic state and vk-extended-dynamic-state is on. A draw asks it once.
bool fixed_state_dynamic();

// Returns the cull, front face, depth and stencil state of a draw into `t` with the state now:
// what pipeline_for bakes into the key, or what the draw records as dynamic state.
FixedState fixed_state(const Target& t);

// ---- Defined in vk_pipeline_prewarm.cpp ----

// Returns program `p`'s identity across runs: a hash of its SPIR-V stages and of whether it uses
// the material pages and dynamic uniforms, which decide its layout.
std::uint64_t pipeline_identity(const Program& p);

// Reads the manifest saved beside the pipeline cache file `cache`, aging each key by a run.
// Nothing with `cache` empty or pipeline-prewarm off; a damaged manifest is logged and dropped.
// `cached` is whether the driver took that file's data: without it the seed's keys are made again.
void load_pipeline_manifest(const std::filesystem::path& cache, bool cached);

// Destroys the seed's pipelines that no draw used for kSeedKeptFrames frames: only the first run
// makes them, and the driver's cache keeps what a later draw needs. Called as a frame ends.
void release_undrawn_seed();

// Saves the manifest beside the pipeline cache file it was read for, leaving out keys no run has
// used for kManifestMaxAge runs and keeping at most kManifestKeys. Nothing with pipeline-prewarm
// off. Call after stop_pipeline_prewarm.
void save_pipeline_manifest();

// Returns the manifest's entries as save_pipeline_manifest saves them; none with no file kept.
std::vector<ManifestEntry> manifest_entries();

// Saves `entries` as the manifest at `path`, logging a failure. Any thread: it reads nothing else.
void write_manifest(const std::filesystem::path& path, std::span<const ManifestEntry> entries);

// Whether the manifest has keys this machine's driver does not hold: the seed's on a first run,
// and every key after a driver change. All programs are then made ahead at once, before the first
// level (polaris/enhanced/renderer/programs_ahead.h).
bool programs_wait();

// Whether such a key is of the program with `identity`, and no linked program has it already.
bool program_waits(std::uint64_t identity);

// Ends that: a key left over belongs to no program this device links, so no later run waits for it.
void settle_programs();

// Adds key `k` of program `p` to the manifest, as made by this run, unless the program has no
// identity or the manifest is full; a key already there becomes this run's again.
void record_manifest_key(const Program& p, const PipelineKey& k);

// Notes program `p`'s identity and queues the manifest's keys of that identity for the pre-warm
// worker, which it starts if it is not running. For link_program, once `p` is linked. A program
// linked from kept objects (vk-program-keep) queues only what it does not have yet.
void prewarm_program(Program& p);

// Takes back the pre-warm's jobs of program `serial` and waits for the one being made, then
// destroys what the worker made for it that no draw took; with `keep` that goes into the tables
// instead, for a program whose objects are kept. For a program's release, before its modules and
// layout go.
void prewarm_forget(std::uint64_t serial, bool keep = false);

// Stops the pre-warm workers and waits for them, and destroys the pipelines and parts they made
// that no draw took. For the backend's close, before the programs are released.
void stop_pipeline_prewarm();

// Moves what the workers have made into the tables, if their lock is free: a whole pipeline
// replaces the one a draw linked for its key (retired once this frame is done). For the start of
// a frame's recording, so that a retired pipeline waits for this frame's fence.
void collect_prewarm();

// Destroys the parts of pipelines program `serial` owns (vk-pipeline-library), once the frames
// that may still draw with what was linked from them are done. For a program's release.
void release_program_libraries(std::uint64_t serial);

// Gives the parts of pipelines program `from` owns to program `to` (vk-program-keep).
void rename_program_libraries(std::uint64_t from, std::uint64_t to);

// Destroys every part of pipelines left. For the backend's close, after the device is idle.
void destroy_pipeline_libraries();

// ---- Defined in vk_pipeline_cache.cpp ----

// Saves the manifest and the pipeline cache now, on a thread of its own, if new pipelines were
// made since the last save; the SPIR-V cache too. For a level's load and every few minutes, so
// that a run that does not end cleanly (killed, crashed) keeps what it made.
void save_pipeline_caches_soon(bool spirv);

// ---- Defined in vk_pipelines.cpp ----

// The kind of number a shader input of `type` holds: 0 float, 1 unsigned, 2 signed.
int input_kind(glsl::Type type);

// The graphics pipeline for program `p` drawing `mode` into `t` with the current state and the
// `count` vertex `inputs`, made once per key (through the pipeline cache) and kept.
VkPipeline pipeline_for(
    Program& p, VkPrimitiveTopology mode, const Target& t, const Input* inputs, std::uint32_t count
);

// ---- Defined in vk_descriptors.cpp ----

// A descriptor set of `layout` from this frame's pools, adding a pool when they are full.
// VK_NULL_HANDLE when none can be made.
VkDescriptorSet allocate_set(VkDescriptorSetLayout layout);

// What sampler uniform `i` of program `p` reads now (what is bound to its unit), or the fallback of
// the shader's type when nothing usable is bound.
Sampled sampled(
    const Program& p,
    std::size_t i,
    bool fallback_only = false,
    bool reuse_image = false,
    DrawSubmissionProfile* profile = nullptr
);

// Returns the renderer texture currently supplying one sampler, or null for the immutable fallback.
Texture* sampled_texture(const Program& program, std::size_t uniform);

// The descriptor set with program `p`'s uniform blocks, default uniforms and `samplers` for
// this draw, reused while the same resources are bound this frame. VK_NULL_HANDLE for a
// program that binds nothing.
//
// Hot path: with vk-draw-cache its temporaries are Context::scratch's and its sets
// Program::set_cache, so a draw that finds its set allocates nothing; off, the reference path
// builds them as vectors and keys Program::descriptor_sets by a copy of the key.
VkDescriptorSet descriptors(
    Program& p, std::span<const Sampled> samplers, std::span<const BufferRef> storage = {}
);

// ---- Defined in vk_resources.cpp ----

// Returns the byte extent of a supported complete buffer-to-image transfer, or zero for
// unsupported storage.
VkDeviceSize buffer_image_bytes(const Image& image);

// Records the validated full-image copy without adding barriers or submissions.
void record_buffer_image_copy(const BufferRef& source, Image& destination);

// ---- Defined in vk_compute.cpp ----

// Runs the current program's compute pipeline outside a rendering pass.
void dispatch_compute(unsigned x, unsigned y, unsigned z);

// Orders what shaders wrote before every later use of it.
void memory_barrier();

// ---- Defined in objects.cpp ----

// The pixels given for a level of a texture: its size, and where they are, as its format keeps them
// and with rows tightly packed; null leaves the level undefined.
struct LevelPixels {
    int width = 0;
    int height = 0;
    const void* pixels = nullptr;
};

// Makes level `level` of `texture` in `format`; level 0 starts the texture anew. Returns false when the device cannot make it.
bool define_level(
    Texture& texture, int level, renderer::gpu::Format format, const LevelPixels& given
);

// The same for a format of pixel blocks, all of which are at `pixels`.
bool define_block_level(
    Texture& texture, int level, renderer::gpu::Format format, const LevelPixels& given
);

// Replaces the pixels of level `level` from `place` (x, y) on.
void update_level(
    const Texture& texture, int level, std::array<int, 2> place, const LevelPixels& given
);

// Makes the smaller levels of `texture` from its first one.
void make_chain(Texture& texture);

// Frees texture `name` once no frame in flight reads it, and takes it out of every place.
void drop_texture(unsigned name);

// Makes `buffer` hold `size` bytes, those at `data` or zeros for null. One that is `written_once`
// can move into the GPU's own memory.
void fill_buffer(Buffer& buffer, const void* data, std::size_t size, bool written_once);

// Replaces `size` bytes of `buffer` from `offset` on, which must lie inside it.
void update_buffer(Buffer& buffer, std::size_t offset, std::size_t size, const void* data);

// Frees buffer `name` once no frame in flight reads it.
void drop_buffer(unsigned name);

// Makes the place for a texture of `kind` (no cube) of texture unit `unit` hold texture `name`.
void bind_texture_at(std::size_t unit, SamplerKind kind, unsigned name);

// Notes that shaders may write `buffer`, which then stays in one place for them.
void mark_storage(Buffer& buffer);

// Makes storage binding `index` hold `buffer`, which shaders may then write.
void bind_storage_at(std::size_t index, unsigned buffer);

// ---- Defined in vk_draw.cpp ----

// The bound vertex array, or vertex array 0.
VertexArray& vertex_array();

// Records one draw with the current state: `count` vertices or indices from `first`, or the
// indices of `index_type` at `index_offset` when `indexed`, `instances` times. With `gpu_page`
// it is command `gpu_command` of that GPU-driven page: the instances come from the page's
// culled output and the draw is indirect, merged with its neighbours where it can be.
// `indirect_buffer`, when nonzero, supplies an independent compute-written indexed command at
// offset zero.
void draw(
    VkPrimitiveTopology mode,
    int count,
    int instances,
    bool indexed,
    VkIndexType index_type,
    std::uintptr_t index_offset,
    int first,
    GpuPage* gpu_page = nullptr,
    unsigned gpu_command = 0,
    unsigned indirect_buffer = 0,
    unsigned gpu_draw_count = 1
);

// True when the native material path is on: the device can index its textures and
// OPENRAC_GPU_MATERIALS_OFF is unset.
bool material_enabled();

// Whether the native material path would read uniform `name` of a program with vertex stage
// `vertex` from its draw's record: such a uniform is no mode constant (shader variants).
bool material_takes(const std::string& vertex, std::string_view name);

// Prepares program `p` for the native material path when its shaders draw meshes (a model
// matrix and material uniforms); true, with nothing done, for any other program. False when
// the preparation fails.
bool material_program(Program& p, const std::string& vertex, const std::string& fragment);

// Program `p`'s fragment stage with its colour output (location 0) clamped to 0..1 as it ends, as
// an 8-bit target clamps what it is given (Image::clamp_writes): made from the program's sources
// the first time, the same way link_program makes the stage; null where it cannot be (then the
// draw uses the stage as it is).
VkShaderModule clamped_fragment(Program& p);

// Empties frame slot `f`'s material pages for a new recording.
void material_reset(Frame& f);

// Destroys every frame's material pages, when the backend closes.
void material_release();

// Makes the GPU-driven culling pipelines the first time; false, for good, once that failed.
bool gpu_make_engine();

// Makes a buffer of `size` bytes for `usage` in device memory, mapped for writing when
// `mapped`. An empty Chunk on failure.
Chunk gpu_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool mapped);

// Empties frame slot `f`'s GPU-driven pages for a new recording.
void gpu_reset(Frame& f);

// gpu_instances (vk.h) carried out: the instances of vertex buffer `buffer` with `bounds`,
// to be culled on the GPU against `view`. An empty batch when GPU-driven drawing is off.
renderer::GpuInstanceBatch gpu_make_batch(
    unsigned buffer,
    std::span<const renderer::GpuCullBounds> bounds,
    const renderer::GpuCullView& view
);

// gpu_register_instances (vk.h) carried out: the instances of vertex buffer `buffer` with
// `bounds` appended to the resident words. False when GPU-driven drawing is off.
bool gpu_register(unsigned buffer, std::span<const renderer::GpuCullBounds> bounds);

// gpu_release_instances (vk.h) carried out: every registration forgotten, the device copy let
// go once the frames that read it have retired.
void gpu_release_resident();

// draw_gpu_instances (vk.h) carried out: `count` indices from `first` for each instance of
// `batch` the culling keeps. False for a batch of another recording, or nothing to draw.
bool gpu_submit_draw(
    renderer::GpuInstanceBatch batch,
    unsigned first,
    unsigned count,
    bool short_indices = false,
    int base_vertex = 0
);

// draw_gpu_instance_ranges (vk.h) carried out. False for a batch of another recording, an
// empty list, or a range with no indices or no group in the page.
bool gpu_submit_ranges(
    renderer::GpuInstanceBatch batch, std::span<const renderer::GpuIndexRange> ranges
);

// Records this frame's culling dispatches into `upload`, which runs before `main` draws.
void gpu_record();

// Reads frame slot `f`'s GPU-driven counters for the statistics; its fence has signalled.
void gpu_results(Frame& f);

// Destroys every frame's GPU-driven pages and the culling pipelines, when the backend closes.
void gpu_release();

// ---- Defined in objects.cpp ----

// Records the copy into the default framebuffer that waited (PendingPresent): its clear, then the
// blit, as copy_pictures would have recorded them. Nothing when none waits.
void make_present_copy();

// A copy of colour into a level of a texture: where it starts in both, and its size.
struct LevelCopy {
    int level = 0;
    std::array<int, 2> from{};
    std::array<int, 2> to{};
    std::array<int, 2> size{};
};

// Carries out `what` from framebuffer `source` into `texture`, clipped to both images.
void copy_to_level(unsigned source, const Texture& texture, const LevelCopy& what);

// Copies `staged` into `rect` (x, y, width, height) of level `level` of `image` and leaves the
// image ready to sample.
void upload_level(Image& image, const Slice& staged, int level, std::array<int, 4> rect);

// With validation on, counts and logs a bind of an object that is deleted: its owner went, and
// someone kept the name. It draws as no object does.
template <class T>
void check_live(const Names<T>& names, unsigned name, const char* kind) {
    // Players' runs skip the lookup.
    if (g->messenger == VK_NULL_HANDLE || !names.stale(name)) {
        return;
    }

    ++g->validation_errors;
    log::error("vulkan: {} {} is bound after its delete", kind, name);
}

// Lets go of buffer `b`'s GPU copy and texel views, destroyed once the frame is done with them.
void destroy_buffer(Buffer& b);

// Destroys program `p`'s shader modules, compute pipeline and layouts once the frame is done
// with them.
void release_program(Program& p);

// ---- Defined in vk_present.cpp ----

// Runs and empties the work deferred in frame slot `f` (defer). Its fence has signalled.
void run_deferred(Frame& f);

// Makes the default framebuffer's colour and depth images, `width` by `height`.
bool make_default_framebuffer(int width, int height);

// The present mode for the swap interval asked for (`interval`): immediate, FIFO relaxed or
// FIFO, as the surface offers them; FIFO when nothing else fits.
VkPresentModeKHR present_mode();

// Makes the swapchain anew for the surface at its current size, once the device is idle. True
// with no surface (no window).
bool make_swapchain();

// Publishes the render counters as the frame's vk_* gauges, the frame's own work for counts and
// bytes, the totals for the pipelines and compiles, while the debug tools measure; counts the
// frame as presented in any case. Called by present(), once per frame, before advance().
void publish_counters();

// Selects the next slot; frame() reclaims it only when graphics work needs its resources.
void advance();

// Copies the default framebuffer into the next swapchain image and presents it, making a new
// surface or swapchain first when the old one went. False when it cannot.
bool present_to_screen();

// ---- Defined in vk_device.cpp ----

// The device: a graphics card before an integrated one before one that draws on the CPU, with
// Vulkan 1.1 or later with dynamic rendering, and a queue that draws and shows the window.
bool pick_device(std::string& error);

// Makes the logical device with the features and extensions the backend uses, its queue, the
// memory allocator and the pipeline cache. False with `error` set when it cannot.
bool make_device(std::string& error);

// A new surface for the window, where the old one went (renew_surface).
bool make_surface(SDL_Window* window, std::string& error);

// Fills in the device's name, driver and API versions from its properties.
void describe_device();

// Waits for the device, then destroys all the backend made, the device and the instance last.
void destroy_all();

// ---- Defined in vk_instance.cpp ----

// True when the Vulkan loader offers instance layer `name`.
bool layer_available(const char* name);

// Makes the instance with the extensions the window needs, and the validation layer and its
// messenger when `validation`. False with `error` set when it cannot.
bool make_instance(const Config& config, bool validation, std::string& error);

// ---- Defined in vk_frames.cpp ----

// Makes each frame slot's command pool and buffers, fence, semaphore and timestamp queries.
bool make_frames();

// Makes the dummy buffer (zeros, and the default attributes), its texel views and the 1 by 1
// dummy image, bound where nothing else is.
bool make_dummies();

// Optional profiling resources, owned by the Vulkan context and accessed on the graphics owner.
class TracyPresentZone {
public:
    // Opens a GPU zone named `name` in `command`, at `location`; nothing without GPU timing or
    // without a profiler connected.
    TracyPresentZone(
        VkCommandBuffer command,
        std::string_view name,
        std::source_location location = std::source_location::current()
    );
#ifdef OPENRAC_TRACY
    // Closes the zone.
    ~TracyPresentZone();
#else
    ~TracyPresentZone() = default;
#endif
    TracyPresentZone(const TracyPresentZone&) = delete;
    TracyPresentZone& operator=(const TracyPresentZone&) = delete;

private:
#ifdef OPENRAC_TRACY
    void* m_scope = nullptr;  // The Tracy zone, or null when none was opened.
#endif
};

#ifdef OPENRAC_TRACY
// Makes the Tracy GPU timelines; nothing without timestamp support.
void tracy_gpu_open();
// Collects finished GPU zones into the frame's upload buffer and reopens live zones.
void tracy_gpu_collect();
// Ends every open GPU zone segment before the command buffers end.
void tracy_gpu_end_commands();
// Frees the Tracy GPU timelines after the device is idle.
void tracy_gpu_close();
#else
inline TracyPresentZone::TracyPresentZone(VkCommandBuffer, std::string_view, std::source_location) {
}

inline void tracy_gpu_open() {}

inline void tracy_gpu_collect() {}

inline void tracy_gpu_end_commands() {}

inline void tracy_gpu_close() {}
#endif

}  // namespace openrac::vk::detail
