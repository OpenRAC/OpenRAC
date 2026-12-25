// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The screen (vk_internal.h): the default framebuffer, the swapchain and its present mode, moving
// on to the next frame, a new surface when the old one went, copying a finished frame to the
// window, and the render counters published as the frame's gauges.

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include <SDL3/SDL.h>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/commands/graph_queue.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_immediate_work.h"
#include "polaris/backends/vulkan/graph/graph_presentation.h"
#include "polaris/backends/vulkan/presentation/swapchain_images.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace render_opt = renderer::render_opt;

namespace {

// ---- The render counters ----

// How a render counter's gauge reads it: the part the frame added, or the total so far (the
// cumulative counts, and the bytes held now for the buffers' CPU copies).
enum class Span : std::uint8_t {
    Frame,
    Total,
};

// One render counter published as a gauge (docs/port/RENDER_PERF.md, "The counters").
struct Gauge {
    std::string_view name;                      // The gauge's name, vk_ and the counter's.
    std::uint64_t SubmissionCounters::* value;  // The counter it reads.
    Span span;                                  // Whether it shows the frame's part or the total.
};

// The render counters other than the commands, in the order of SubmissionCounters.
// clang-format off: one gauge per row.
constexpr auto kGauges = std::to_array<Gauge>({
    {"vk_pipelines_created", &SubmissionCounters::pipelines_created, Span::Total},
    {"vk_pipelines_linked", &SubmissionCounters::pipelines_linked, Span::Total},
    {"vk_mode_pipelines", &SubmissionCounters::mode_pipelines, Span::Total},
    {"vk_pipelines_created_after_warmup", &SubmissionCounters::pipelines_created_after_warmup,
     Span::Total},
    {"vk_descriptor_sets_allocated", &SubmissionCounters::descriptor_sets_allocated, Span::Frame},
    {"vk_descriptor_writes", &SubmissionCounters::descriptor_writes, Span::Frame},
    {"vk_render_passes", &SubmissionCounters::render_passes, Span::Frame},
    {"vk_attachment_load_bytes", &SubmissionCounters::attachment_load_bytes, Span::Frame},
    {"vk_attachment_store_bytes", &SubmissionCounters::attachment_store_bytes, Span::Frame},
    {"vk_barriers", &SubmissionCounters::barriers, Span::Frame},
    {"vk_barriers_all_commands", &SubmissionCounters::barriers_all_commands, Span::Frame},
    {"vk_submits", &SubmissionCounters::submits, Span::Frame},
    {"vk_frames_presented", &SubmissionCounters::frames_presented, Span::Total},
    {"vk_fullscreen_copies", &SubmissionCounters::fullscreen_copies, Span::Frame},
    {"vk_ring_bytes", &SubmissionCounters::ring_bytes, Span::Frame},
    {"vk_texture_creations", &SubmissionCounters::texture_creations, Span::Frame},
    {"vk_texture_upload_bytes", &SubmissionCounters::texture_upload_bytes, Span::Frame},
    {"vk_buffer_static_bytes_host_visible", &SubmissionCounters::buffer_static_bytes_host_visible,
     Span::Total},
    {"vk_cpu_mirror_bytes", &SubmissionCounters::cpu_mirror_bytes, Span::Total},
    {"vk_gpu_payload_bytes", &SubmissionCounters::gpu_payload_bytes, Span::Frame},
    {"vk_shader_fp16_ops", &SubmissionCounters::shader_fp16_ops, Span::Total},
    {"vk_shader_fp32_ops", &SubmissionCounters::shader_fp32_ops, Span::Total},
    {"vk_shader_fp16_modules", &SubmissionCounters::shader_fp16_modules, Span::Total},
    {"vk_shader_compiles", &SubmissionCounters::shader_compiles, Span::Total},
    {"vk_program_reuses", &SubmissionCounters::program_reuses, Span::Total},
});
// clang-format on

// The gauge of each kind of command, in the order of Command.
constexpr std::array<std::string_view, kCommandKinds> kCommandGauges = {
    "vk_cmds_bind_pipeline",
    "vk_cmds_bind_descriptors",
    "vk_cmds_bind_buffers",
    "vk_cmds_dynamic_state",
    "vk_cmds_draw",
    "vk_cmds_barrier",
    "vk_cmds_copy",
    "vk_cmds_dispatch",
    "vk_cmds_render_pass",
    "vk_cmds_query",
    "vk_cmds_other",
};

// Returns the value of `gauge` from the counters `now`, given those of the frame before.
double gauge_value(
    const Gauge& gauge, const SubmissionCounters& now, const SubmissionCounters& before
) {
    const std::uint64_t total = now.*gauge.value;

    return static_cast<double>(gauge.span == Span::Total ? total : total - before.*gauge.value);
}

// ---- The device, the screen and the frames ----

// Makes one of the default framebuffer's images: one level, one sample.
ImagePtr default_image(const Format& f, int width, int height) {
    ImagePtr image = make_image(f, width, height, 1, VK_SAMPLE_COUNT_1_BIT);

    return image;
}

// Makes the surface and swapchain again: back from the background on Android, the window is a new
// one and the old surface draws nowhere. False when there is no surface yet.
bool renew_surface() {
    crash::breadcrumb("Vulkan renew surface");
    require_success(vkDeviceWaitIdle(g->device), "wait before surface renewal");
    release_hdr_views();

    // The old swapchain belongs to the old surface, so it goes first.
    if (g->swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
        g->swapchain = VK_NULL_HANDLE;
    }

    // The old surface draws nowhere now.
    if (g->surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g->instance, g->surface, nullptr);
        g->surface = VK_NULL_HANDLE;
    }

    struct SurfaceCreation {
        SDL_Window* window;
        std::string error;
        std::exception_ptr failure;
        bool created = false;
    } creation{g->window, {}, {}};

    const bool dispatched = SDL_RunOnMainThread(
        [](void* argument) {
            auto& request = *static_cast<SurfaceCreation*>(argument);

            // An exception cannot leave SDL's callback: it is kept and thrown again on this thread.
            try {
                request.created = make_surface(request.window, request.error);
            } catch (...) {
                request.failure = std::current_exception();
            }
        },
        &creation,
        true
    );

    // A failure on the main thread goes on here as it was thrown.
    if (creation.failure) {
        std::rethrow_exception(creation.failure);
    }

    // No window yet, or SDL could not make the surface: the next frame tries again.
    if (!dispatched || !creation.created) {
        diagnostic(
            std::format(
                "Vulkan surface renewal deferred: {}",
                dispatched ? creation.error.c_str() : SDL_GetError()
            )
        );
        return false;  // no window yet: tried again with the next frame
    }

    g->swapchain_stale = true;
    log::info("vulkan: the window's surface made again");

    return true;
}

// Makes the surface again when it was lost. False while there is still no surface to draw to.
bool prepare_surface() {
#if defined(OPENRAC_IOS)
    // UIKit can wait for the render worker inside its background notification. Only the game
    // thread may recreate the surface, so the worker can complete without asking SDL for help.
    if (!SDL_IsMainThread()) {
        return !g->surface_lost.load();
    }
#endif
    // A lost surface stays marked lost until it is made again.
    if (g->surface_lost.exchange(false) && !renew_surface()) {
        g->surface_lost = true;
        return false;
    }

    return true;
}

}  // namespace

// ---- The device, the screen and the frames ----

void run_deferred(Frame& f) {
    const auto retired = f.lifetime.complete(true);

    // A failure to run the slot's deferred work is thrown to the caller.
    if (!retired) {
        throw std::runtime_error(retired.error().message);
    }
}

bool make_default_framebuffer(int width, int height) {
    // In half floats while HDR is shown (vk.h, hdr_frame), so the frame's light above white
    // reaches the encode pass; 8-bit otherwise, as always.
    g->default_colour = default_image(
        g->hdr.shown != hdr::Output::Sdr
            ? Format{VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT, 8}
            : Format{VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4},
        width,
        height
    );
    g->default_depth = default_image(
        {g->depth_format,
         VK_IMAGE_ASPECT_DEPTH_BIT
             | (has_stencil(g->depth_format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u),
         4},
        width,
        height
    );
    g->default_width = width;
    g->default_height = height;

    return g->default_colour && g->default_depth;
}

VkPresentModeKHR present_mode() {
    std::uint32_t n = 0;

    // Without the list of modes, FIFO is the one every surface offers (documented: Vulkan spec).
    if (!check(
            vkGetPhysicalDeviceSurfacePresentModesKHR(g->physical, g->surface, &n, nullptr),
            "count present modes"
        )
        || n == 0) {
        return VK_PRESENT_MODE_FIFO_KHR;
    }

    std::vector<VkPresentModeKHR> modes(n);

    // Without the list of modes, FIFO is the one every surface offers (documented: Vulkan spec).
    if (!check(
            vkGetPhysicalDeviceSurfacePresentModesKHR(g->physical, g->surface, &n, modes.data()),
            "read present modes"
        )) {
        return VK_PRESENT_MODE_FIFO_KHR;
    }

    modes.resize(n);
    auto has = [&](VkPresentModeKHR m) {
        return std::find(modes.begin(), modes.end(), m) != modes.end();
    };

    // A swap interval of 0 asks for frames shown as soon as they are done.
    if (g->interval == 0) {
        // Immediate shows the frame at once, tearing allowed.
        if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
            return VK_PRESENT_MODE_IMMEDIATE_KHR;
        }

        // Uncapped without tearing: the latest frame at each refresh, as mailbox, where offered.
        const bool latest = render_opt::enabled(render_opt::Opt::PresentTiming)
                            && g->latest_ready_enabled
                            && has(VK_PRESENT_MODE_FIFO_LATEST_READY_KHR);

        // Taken only when present timing is on and the device enabled the mode.
        if (latest) {
            return VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
        }

        // Mailbox replaces a waiting frame with the newer one and does not tear.
        if (has(VK_PRESENT_MODE_MAILBOX_KHR)) {
            return VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }

    // A negative interval asks for adaptive sync: late frames shown at once, the rest at a refresh.
    if (g->interval < 0 && has(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
        return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    }

    return VK_PRESENT_MODE_FIFO_KHR;
}

namespace {

// VkSurfaceFullScreenExclusiveInfoEXT (vulkan_win32.h, which needs windows.h), the same
// layout: borderless full screen stays a window the desktop composes, as DXGI's flip model.
struct NoExclusiveInfo {
    // NOLINTNEXTLINE(readability-identifier-naming): Vulkan's name for the member
    VkStructureType sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
    // NOLINTNEXTLINE(readability-identifier-naming): Vulkan's name for the member
    void* pNext = nullptr;
    // NOLINTNEXTLINE(readability-identifier-naming): Vulkan's name for the member
    std::int32_t fullScreenExclusive = 2;  // VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT
};

// Waits for the device before the swapchain is made again; once open, a failed wait throws,
// before, making the first swapchain only fails.
bool wait_before_swapchain() {
    const auto idle = vkDeviceWaitIdle(g->device);

    // Once open, a failed wait throws; before, making the first swapchain only fails.
    if (g->open) {
        require_success(idle, "wait before swapchain recreation");
    } else if (!check(idle, "wait before initial swapchain")) {
        return false;
    }

    return true;
}

// Reads the surface's capabilities into `caps`; false when they cannot be read.
bool surface_capabilities(VkSurfaceCapabilitiesKHR& caps) {
    const auto capabilities =
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->physical, g->surface, &caps);

    // A lost surface is marked so the next frame makes it again.
    if (capabilities == VK_ERROR_SURFACE_LOST_KHR) {
        g->surface_lost = true;
    }

    return check(capabilities, "query surface capabilities");
}

// Reads the formats the surface offers into `formats`; false when it offers none.
bool surface_formats(std::vector<VkSurfaceFormatKHR>& formats) {
    std::uint32_t n = 0;

    // A surface with no formats cannot get a swapchain.
    if (!check(
            vkGetPhysicalDeviceSurfaceFormatsKHR(g->physical, g->surface, &n, nullptr),
            "count surface formats"
        )
        || n == 0) {
        return false;
    }

    formats.resize(n);

    // A surface with no formats cannot get a swapchain.
    if (!check(
            vkGetPhysicalDeviceSurfaceFormatsKHR(g->physical, g->surface, &n, formats.data()),
            "read surface formats"
        )) {
        return false;
    }

    formats.resize(n);

    return !formats.empty();
}

// The swapchain's size: the drawable's, or the surface's where it sets it, within its limits.
VkExtent2D swapchain_extent_for(const VkSurfaceCapabilitiesKHR& caps) {
    VkExtent2D extent{
        static_cast<std::uint32_t>(std::max(g->drawable_width, 1)),
        static_cast<std::uint32_t>(std::max(g->drawable_height, 1))
    };
#if !defined(__ANDROID__)
    // 0xFFFFFFFF means the swapchain sets the surface's size (documented: Vulkan spec).
    if (caps.currentExtent.width != 0xFFFFFFFFu) {
        extent = caps.currentExtent;
    }
#endif
    extent.width = std::clamp(
        extent.width, caps.minImageExtent.width, std::max(caps.maxImageExtent.width, 1u)
    );
    extent.height = std::clamp(
        extent.height, caps.minImageExtent.height, std::max(caps.maxImageExtent.height, 1u)
    );

    return extent;
}

// The first composite alpha mode the surface supports, opaque first.
VkCompositeAlphaFlagBitsKHR composite_alpha(const VkSurfaceCapabilitiesKHR& caps) {
    // The first mode the surface supports, opaque first.
    for (const VkCompositeAlphaFlagBitsKHR a :
         {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
          VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
          VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        // Each mode is a single bit of the supported mask.
        if ((caps.supportedCompositeAlpha & a) != 0) {
            return a;
        }
    }

    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
}

// The swapchain's description for `format` and `extent`; sets whether frames show at once.
VkSwapchainCreateInfoKHR swapchain_info(
    const VkSurfaceCapabilitiesKHR& caps, const VkSurfaceFormatKHR& format, VkExtent2D extent
) {
    const bool hdr = g->hdr.shown != hdr::Output::Sdr;

    std::uint32_t count =
        swapchain_images(caps.minImageCount, g->low_latency, kCompositorHoldsImage);

    // A maximum of 0 means no limit (documented: Vulkan spec).
    if (caps.maxImageCount != 0) {
        count = std::min(count, caps.maxImageCount);
    }

    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};

    info.surface = g->surface;
    info.minImageCount = count;
    info.imageFormat = format.format;
    info.imageColorSpace = format.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage =
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | (hdr && g->hdr.direct ? VK_IMAGE_USAGE_STORAGE_BIT : 0u);
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // The system turns the picture to the screen's way up (no pre-rotation of our own).
    info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0
                            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                            : caps.currentTransform;
    info.compositeAlpha = composite_alpha(caps);
    info.presentMode = present_mode();
    g->shows_at_once = info.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR;
    info.clipped = VK_TRUE;
    info.oldSwapchain = g->swapchain;

    return info;
}

// Makes the swapchain `info` describes into `swapchain`, not in exclusive full screen where the
// device can be told so.
VkResult create_swapchain(VkSwapchainCreateInfoKHR info, VkSwapchainKHR& swapchain) {
    NoExclusiveInfo no_exclusive;

    // Only where the device has VK_EXT_full_screen_exclusive, which the structure belongs to.
    if (g->no_exclusive_full_screen) {
        info.pNext = &no_exclusive;
    }

    return vkCreateSwapchainKHR(g->device, &info, nullptr, &swapchain);
}

// Lets the old swapchain and its present semaphores go; its creation retired it.
void drop_old_swapchain() {
    // Passing oldSwapchain retires it even if creation fails.
    release_hdr_views();

    // The old swapchain is retired by the new one's creation, so it goes now.
    if (g->swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g->device, g->swapchain, nullptr);
    }

    g->swapchain = VK_NULL_HANDLE;
    g->swapchain_images.clear();

    // The old swapchain's present semaphores go with it.
    for (VkSemaphore s : g->rendered) {
        vkDestroySemaphore(g->device, s, nullptr);
    }

    g->rendered.clear();
}

// Whether `created` made a swapchain: a lost surface is marked, a lost device while open throws.
bool swapchain_created(VkResult created) {
    // A lost surface is marked so the next frame makes it again.
    if (created == VK_ERROR_SURFACE_LOST_KHR) {
        g->surface_lost = true;
    }

    // A lost device while open is fatal: require_success throws.
    if (created == VK_ERROR_DEVICE_LOST && g->open) {
        require_success(created, "create swapchain");
    }

    return check(created, "create swapchain");
}

// Makes `swapchain`, of `format` and `extent`, the context's; its present ids start again.
void adopt_swapchain(VkSwapchainKHR swapchain, VkFormat format, VkExtent2D extent) {
    g->swapchain = swapchain;
    g->swapchain_format = format;
    g->swapchain_extent = extent;
    // Present ids count per swapchain: the new one's start again.
    g->present_serial = 0;
    g->present_seen = PresentTiming{};
}

// Gets `swapchain`'s images and a present semaphore for each; false, with the swapchain
// destroyed, when one cannot be had.
bool take_swapchain_images(VkSwapchainKHR swapchain) {
    const auto abandon = [&] {
        // Lambda called only here, on the render thread, when getting the new images fails.
        for (VkSemaphore semaphore : g->rendered) {
            vkDestroySemaphore(g->device, semaphore, nullptr);
        }

        g->rendered.clear();
        g->swapchain_images.clear();
        vkDestroySwapchainKHR(g->device, swapchain, nullptr);
        g->swapchain = VK_NULL_HANDLE;
        return false;
    };
    std::uint32_t n = 0;

    // A swapchain with no images cannot be used.
    if (!check(vkGetSwapchainImagesKHR(g->device, swapchain, &n, nullptr), "count swapchain images")
        || n == 0) {
        return abandon();
    }

    g->swapchain_images.resize(n);

    // A swapchain with no images cannot be used.
    if (!check(
            vkGetSwapchainImagesKHR(g->device, swapchain, &n, g->swapchain_images.data()),
            "read swapchain images"
        )
        || n == 0) {
        return abandon();
    }

    g->swapchain_images.resize(n);
    g->rendered.assign(n, VK_NULL_HANDLE);

    // One semaphore per image, signalled when its frame is rendered.
    for (VkSemaphore& s : g->rendered) {
        const VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};

        // Without its semaphore an image cannot be presented, so the whole swapchain goes.
        if (!check(vkCreateSemaphore(g->device, &si, nullptr, &s), "create present semaphore")) {
            return abandon();
        }
    }

    return true;
}

}  // namespace

bool make_swapchain() {
    // No surface yet: nothing to make, and not a failure.
    if (g->surface == VK_NULL_HANDLE) {
        return true;
    }

    crash::breadcrumb("Vulkan recreate swapchain");
    VkSurfaceCapabilitiesKHR caps{};
    std::vector<VkSurfaceFormatKHR> formats;

    // Without the wait, the capabilities or a format, no swapchain can be made.
    if (!wait_before_swapchain() || !surface_capabilities(caps) || !surface_formats(formats)) {
        return false;
    }

    // A linear format: the picture is in the display's own (gamma) space already, as on the GS;
    // or, asked for and offered, an HDR one the encode pass writes (surface_format.h).
    const VkSurfaceFormatKHR format = choose_hdr_format(formats, caps);
    const bool hdr = g->hdr.shown != hdr::Output::Sdr;
    const VkExtent2D extent = swapchain_extent_for(caps);

    // A zero size means the window is minimised; it is made again when shown.
    if (extent.width == 0 || extent.height == 0) {
        return false;  // minimised: made again when it is shown
    }

    const VkSwapchainCreateInfoKHR info = swapchain_info(caps, format, extent);
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    const auto created = create_swapchain(info, swapchain);

    drop_old_swapchain();

    // No swapchain: the caller tries again later.
    if (!swapchain_created(created)) {
        return false;
    }

    adopt_swapchain(swapchain, format.format, extent);

    // Without its images and semaphores the swapchain cannot be used.
    if (!take_swapchain_images(swapchain)) {
        return false;
    }

    hdr_swapchain_made(format);
    g->swapchain_stale = false;
    diagnostic(
        std::format(
            "Vulkan swapchain: {}x{}, {} images, format {}, present mode {}, HDR {}",
            extent.width,
            extent.height,
            g->swapchain_images.size(),
            int(format.format),
            int(info.presentMode),
            hdr
        )
    );

    return true;
}

void publish_counters() {
    ++g->submission.frames_presented;
    const SubmissionCounters& now = g->submission;

    // Nobody is measuring: the next frame that is measured shows only its own part.
    if (!stats::enabled()) {
        g->published = now;
        g->where.clear();
        return;
    }

    const SubmissionCounters& before = g->published;

    // The counts and bytes, each as its row of the table says.
    for (const Gauge& gauge : kGauges) {
        stats::gauge(gauge.name, gauge_value(gauge, now, before));
    }

    // Where the frame's passes were split and the whole picture copied (count_where).
    for (auto& [event, count] : g->where) {
        stats::gauge(event, count);
        count = 0.0;
    }

    stats::gauge(
        "vk_cmds_recorded", static_cast<double>(commands_recorded(now) - commands_recorded(before))
    );

    // The frame's commands of each kind.
    for (std::size_t kind = 0; kind < kCommandKinds; ++kind) {
        stats::gauge(
            kCommandGauges[kind], static_cast<double>(now.commands[kind] - before.commands[kind])
        );
    }

    stats::gauge("shader_compile_s", now.shader_compile_s);
    stats::gauge("pipeline_compile_s", g->pipeline_compile_s.load(std::memory_order_relaxed));
    stats::gauge(
        "pipeline_creation_calls",
        static_cast<double>(g->pipeline_creation_calls.load(std::memory_order_relaxed))
    );
    stats::gauge("vk_gpu_timestamps", g->timestamp_bits != 0 ? 1.0 : 0.0);
    // The presentation's timing: whether presents can be waited on, whether one has been
    // seen finished, and how long the frame waited for a free swapchain image.
    stats::gauge("present_wait_supported", g->present_wait_enabled ? 1.0 : 0.0);
    stats::gauge("present_time_known", g->present_seen.known ? 1.0 : 0.0);
    stats::gauge("acquire_wait_s", g->acquire_wait_s);
    g->published = now;
}

// Selects the next slot without blocking simulation or CPU scene preparation after presentation.
void advance() {
    g->frame = (g->frame + 1) % kFrames;
    ++g->frame_count;
    g->frame_pending = true;
}

namespace {

// The slot of the frame queued before this one.
Frame& previous_frame() {
    return g->frames[static_cast<std::size_t>((g->frame + kFrames - 1) % kFrames)];
}

// Low-latency frames: waits until the frame before this one is done on the GPU (one in flight),
// counted with the frame's GPU waits; the seconds waited, 0 when it was not queued.
double wait_for_previous_frame() {
    const Frame& last = previous_frame();

    // A slot that was never queued has nothing to wait for.
    if (!last.submitted) {
        return 0.0;
    }

    const stats::Scope wait("vulkan frame wait", profiling::ZoneColour::Idle);
    const Clock::time_point start = Clock::now();

    crash::breadcrumb("Vulkan previous frame fence wait");

    // A fence wait that fails means the device is lost.
    if (!check(
            vkWaitForFences(g->device, 1, &last.fence, VK_TRUE, UINT64_MAX), "previous frame fence"
        )) {
        throw std::runtime_error("cannot wait for the previous Vulkan frame");
    }

    crash::breadcrumb("Vulkan previous frame fence signalled");
    const double waited = seconds_since(start);

    g->measures.wait_s += waited;

    return waited;
}

// Moves `image` back into `layout` after a copy, in the frame's main commands. An image with no
// known layout yet, or one per mip, is left where the copy put it.
void restore_layout(Image& image, VkImageLayout layout) {
    // The layout is unknown, per mip, or already right: nothing to move.
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED || layout == VK_IMAGE_LAYOUT_MAX_ENUM
        || image.layout == layout) {
        return;
    }

    barrier(cmd_for(&image, true), image, layout);
}

// Waits until the slot's last submission is done on the GPU, before its pools are reset, and
// reads its timings.
void wait_for_slot(Frame& f) {
    // A slot never queued, or already waited for, has nothing to wait for.
    if (!f.submitted) {
        return;
    }

    const stats::Scope wait("vulkan frame wait", profiling::ZoneColour::Idle);
    const Clock::time_point start = Clock::now();

    crash::breadcrumb("Vulkan frame slot fence wait");
    require_success(
        vkWaitForFences(g->device, 1, &f.fence, VK_TRUE, UINT64_MAX), "frame-slot fence"
    );
    crash::breadcrumb("Vulkan frame slot fence signalled");
    g->measures.wait_s += seconds_since(start);
    timing_results(f);
    f.submitted = false;
}

// Empties the slot for the new frame: its deferred work run, its timings, command and
// descriptor pools and upload ring reset, and its command buffers begun.
void reset_slot(Frame& f) {
    run_deferred(f);
    f.timings.clear();
    f.timestamp_used = 0;
    f.active_timing = -1;
    require_success(vkResetCommandPool(g->device, f.pool, 0), "reset frame pool");

    // Each descriptor pool of the slot is emptied for the new frame.
    for (VkDescriptorPool pool : f.pools) {
        require_success(vkResetDescriptorPool(g->device, pool, 0), "reset frame descriptors");
    }

    f.pool_at = 0;
    reset_upload_ring(f);
    begin_buffers();
}

// A copy that waited for a screen there was not (no window, or none shown): made now, so the
// default framebuffer holds what copy_pictures put there. A graph that runs this has already
// read the two images' layouts, so the copy puts them back as it found them.
void finish_present_copy() {
    // No copy waits.
    if (!g->present_copy.pending) {
        return;
    }

    const ImagePtr source = g->present_copy.source;
    const ImagePtr screen = g->default_colour;
    const VkImageLayout source_layout = source->layout;
    const VkImageLayout screen_layout = screen->layout;

    make_present_copy();
    restore_layout(*source, source_layout);
    restore_layout(*screen, screen_layout);
}
}  // namespace

// Pools and upload memory remain untouched until this slot's previous submission has completed.
void prepare_frame() {
    // No context, or the slot is already prepared for this frame.
    if (!g || !g->frame_pending) {
        return;
    }

    const profiling::Zone trace("Prepare Vulkan frame slot");
    Frame& f = g->frames[static_cast<std::size_t>(g->frame)];

    // Low-latency frames: the frame before this one is done on the GPU first (one in flight). A
    // frame whose beginning the frontend noted (latency_sleep), once the times are known, is
    // recorded meanwhile and waits for it only as it is queued (queue_after_previous): the GPU
    // still has one frame at a time, and the CPU's recording no longer waits behind it.
    g->latency.deferred = g->low_latency && g->latency.marked && g->latency.sleep.known();

    // Low-latency frames whose wait is not deferred wait here, before the slot is reused.
    if (g->low_latency && !g->latency.deferred) {
        wait_for_previous_frame();
    }

    wait_for_slot(f);
    // Helpers below also access frame(); exclusive graphics ownership prevents concurrent reuse.
    g->frame_pending = false;
    reset_slot(f);

    // What the pre-warm workers made since, a whole pipeline in place of a linked one retired
    // with this frame; and, every two minutes that made new pipelines, the caches saved on a
    // thread of their own, so a run killed or crashed keeps them.
    collect_prewarm();

    // The caches are saved at most every two minutes.
    if (Clock::now() - g->saved_at >= std::chrono::minutes(2)) {
        save_pipeline_caches_soon(false);
    }

    finish_present_copy();
}

void queue_after_previous() {
    auto& l = g->latency;

    // Only a frame whose beginning the frontend noted is measured.
    if (!l.marked) {
        return;
    }

    // The frame's own work: from its beginning to here, without the waits for the GPU in it.
    double wait = g->measures.wait_s - l.waited;
    const double work = seconds_since(l.began) - wait;

    // Its wait for the frame before it, left by prepare_frame: what is left of it is what the next
    // frame's sleep could have taken as well.
    if (l.deferred && previous_frame().submitted) {
        wait = wait_for_previous_frame();
    }

    l.sleep.cpu_frame(work, l.slept, wait);
    l.marked = false;
    l.deferred = false;
}

namespace {

// True when present-timing is on: present ids given and their waits polled.
bool timing_on() {
    return render_opt::enabled(render_opt::Opt::PresentTiming);
}

// Waits at most `timeout_ns` for the last numbered present to finish, and when it has, keeps the
// moment it was seen (g->present_seen). False when there is nothing to wait for or it is not done.
bool note_finished_presents(std::uint64_t timeout_ns) {
    const std::uint64_t id = g->present_serial;

    // No numbered present waits, or the last one was seen already.
    if (!timing_on() || !g->present_wait_enabled || g->swapchain == VK_NULL_HANDLE || id == 0
        || g->present_seen.id == id) {
        return g->present_seen.known && g->present_seen.id == id && id != 0;
    }

    const VkResult r = vkWaitForPresentKHR(g->device, g->swapchain, id, timeout_ns);

    // Not yet shown (a timeout), or the swapchain went: nothing more is known.
    if (r != VK_SUCCESS) {
        return false;
    }

    g->present_seen.known = true;
    g->present_seen.id = id;
    g->present_seen.visible = Clock::now();

    return true;
}

// True when the screen's format holds what the default framebuffer's does, eight unsigned bits a
// channel without sRGB encoding, so that a blit into either rounds the same.
bool same_numbers_as_default(VkFormat screen) {
    return screen == VK_FORMAT_B8G8R8A8_UNORM || screen == VK_FORMAT_R8G8B8A8_UNORM;
}

// True when the copy that waits (PendingPresent) can go straight into a screen of the swapchain's
// size and format: the two-step path's second copy is then 1:1 and NEAREST, so one blit is exact.
bool composable() {
    const Image& colour = *g->default_colour;
    const VkExtent2D screen = g->swapchain_extent;

    return g->present_copy.pending && same_numbers_as_default(g->swapchain_format)
           && colour.width == static_cast<int>(screen.width)
           && colour.height == static_cast<int>(screen.height);
}

// `region` of the default framebuffer as a region of a screen of `extent`, whose rows are flipped
// relative to the render target's rows.
renderer::graph::BlitRegion screen_region(
    const VkImageBlit& region, VkFilter filter, VkExtent2D extent
) {
    const int height = static_cast<int>(extent.height);

    return {
        {region.srcOffsets[0].x, region.srcOffsets[0].y},
        {region.srcOffsets[1].x, region.srcOffsets[1].y},
        {region.dstOffsets[0].x, height - region.dstOffsets[0].y},
        {region.dstOffsets[1].x, height - region.dstOffsets[1].y},
        filter == VK_FILTER_LINEAR
    };
}

// Records into `cmd` the copy that waited, `waiting`, into `destination` of `extent`: its clear,
// the picture, and the bars around it. `screen`: the destination is the swapchain's.
Result<void> record_composed(
    VkCommandBuffer cmd,
    const PendingPresent& waiting,
    Image& destination,
    bool screen,
    VkExtent2D extent
) {
    auto picture = screen_region(waiting.region, waiting.filter, extent);

    picture.clear = std::to_array(waiting.clear.float32);

    // The picture alone is the graph's own blit.
    if (waiting.bar_count == 0) {
        return record_presentation_blit(cmd, waiting.source, destination, screen, picture);
    }

    waiting.bars->touched = g->recording;

    // hold_bar_copy left the bars' picture ready to be copied from.
    return record_presentation(cmd, waiting.source, destination, screen, [&] {
        record_graph_blit(cmd, picture, *waiting.source, destination);

        // Each bar, beside the picture: no copy writes another's pixels.
        for (std::uint32_t n = 0; n < waiting.bar_count; ++n) {
            record_graph_blit(
                cmd,
                screen_region(waiting.bar_regions.at(n), VK_FILTER_LINEAR, extent),
                *waiting.bars,
                destination
            );
        }
    });
}

// The region that copies all of `source` into a screen of `extent`, rows flipped, filtered when
// the sizes differ.
renderer::graph::BlitRegion default_copy_region(const Image& source, VkExtent2D extent) {
    const int width = static_cast<int>(extent.width);
    const int height = static_cast<int>(extent.height);

    return {
        {0, 0},
        {source.width, source.height},
        {0, height},
        {width, 0},
        source.width != width || source.height != height
    };
}

// Makes the surface and, when it is stale or was never made, the swapchain; false when the frame
// cannot be shown.
bool ready_swapchain() {
    // No surface to draw to: the frame is not shown.
    if (!prepare_surface()) {
        return false;
    }

    // A swapchain marked stale or never made is made before acquiring; when the surface cannot
    // take one now, the frame is not shown.
    if (g->swapchain_stale || g->swapchain == VK_NULL_HANDLE) {
        return make_swapchain();
    }

    return true;
}

// Asks for the next free image of the swapchain into `index`, measured: the game thread blocks
// here.
VkResult acquire_next(const Frame& f, std::uint32_t& index) {
    const Clock::time_point acquiring = Clock::now();
    const stats::Scope step("vulkan acquire");
    const profiling::Zone acquire_trace("Acquire swapchain image");

    crash::breadcrumb("Vulkan acquire swapchain image");
    const VkResult r = vkAcquireNextImageKHR(
        g->device, g->swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &index
    );

    g->acquire_wait_s = seconds_since(acquiring);

    return r;
}

// Acquires the image the frame goes into, the swapchain made again once when it is out of date;
// false when the frame is not shown.
bool acquire_image(const Frame& f, std::uint32_t& index) {
    VkResult r = acquire_next(f, index);

    // The swapchain no longer matches the surface: make it again and acquire once more.
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        diagnostic("Vulkan acquire: swapchain out of date");

        // The surface cannot take a swapchain now, so the frame is not shown.
        if (!make_swapchain()) {
            return false;
        }

        crash::breadcrumb("Vulkan reacquire swapchain image");
        r = vkAcquireNextImageKHR(
            g->device, g->swapchain, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &index
        );
    }

    // A lost surface is made again on the next frame; this one is not shown.
    if (r == VK_ERROR_SURFACE_LOST_KHR) {
        g->surface_lost = true;
        crash::breadcrumb("Vulkan acquire: surface lost");
        diagnostic("Vulkan acquire: VK_ERROR_SURFACE_LOST_KHR");
        return false;
    }

    // Still out of date after making it again: the next frame tries.
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        g->swapchain_stale = true;
        return false;
    }

    // Suboptimal still gives an image to present; any other failure is fatal.
    if (r != VK_SUBOPTIMAL_KHR) {
        require_success(r, "acquire swapchain image");
    }

    return true;
}

// Records into `cmd` the copy of the frame (or of the copy that waited, when `composed`) into
// the swapchain's image `index`.
void record_screen_copy(VkCommandBuffer cmd, std::uint32_t index, bool composed) {
    Image borrowed;

    borrowed.image = g->swapchain_images[index];
    borrowed.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    borrowed.width = static_cast<int>(g->swapchain_extent.width);
    borrowed.height = static_cast<int>(g->swapchain_extent.height);

    const auto recorded =
        composed ? record_composed(cmd, g->present_copy, borrowed, true, g->swapchain_extent)
                 : record_presentation_blit(
                       cmd,
                       g->default_colour,
                       borrowed,
                       true,
                       default_copy_region(*g->default_colour, g->swapchain_extent)
                   );

    // A failed recording leaves the command buffer unusable, so it throws.
    if (!recorded) {
        throw std::runtime_error(recorded.error().message);
    }

    // The copy that waited for the screen is done.
    if (composed) {
        g->present_copy = {};
    }
}

// Hands `presentation` to the queue, numbered when present-timing is on; a lost surface or a
// stale swapchain is made again at the next frame.
void queue_present(const renderer::graph::PresentImage& presentation) {
    const void* extensions = nullptr;
    VkPresentIdKHR id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
    const std::uint64_t serial = g->present_serial + 1;

    // Each present numbered, so that its wait can say when it reached the screen.
    if (timing_on() && g->present_id_enabled) {
        id.swapchainCount = 1;
        id.pPresentIds = &serial;
        extensions = &id;
        g->present_serial = serial;
    }

    VkResult r = VK_SUCCESS;

    {
        const profiling::Zone present_trace("Queue present");
        crash::breadcrumb("Vulkan queue present");
        r = present_graph_queue(g->queue, presentation, extensions);
        crash::breadcrumb("Vulkan queue present returned");
    }

    // A lost surface is made again on the next frame.
    if (r == VK_ERROR_SURFACE_LOST_KHR) {
        g->surface_lost = true;
        crash::breadcrumb("Vulkan present: surface lost");
        diagnostic("Vulkan present: VK_ERROR_SURFACE_LOST_KHR");
        return;  // Rendering was already submitted.
    }
#if defined(__ANDROID__)
    // Android says "suboptimal" for every frame of a turned screen that the system turns itself.
    const bool stale = r == VK_ERROR_OUT_OF_DATE_KHR;
#else
    const bool stale = r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR;
#endif
    // A stale swapchain is made again at the next frame; suboptimal still presented, anything
    // else fatal.
    if (stale) {
        g->swapchain_stale = true;
        diagnostic(std::format("Vulkan present: swapchain needs recreation ({})", int(r)));
    } else if (r != VK_SUBOPTIMAL_KHR) {
        require_success(r, "queue present");
    }
}

}  // namespace

bool present_to_screen() {
    const stats::Scope pass("vulkan present");

    // No surface or swapchain to draw to: the frame is not shown.
    if (!ready_swapchain()) {
        return false;
    }

    const Frame& f = frame();
    std::uint32_t index = 0;

    note_finished_presents(0);

    // No image to draw to: the frame is not shown.
    if (!acquire_image(f, index)) {
        return false;
    }

    crash::breadcrumb("Vulkan swapchain image acquired");
    end_rendering(PassEnd::Present);
    const bool composed = composable();

    // A copy that cannot go straight to the screen goes into the window first, in `main`.
    if (!composed) {
        make_present_copy();
    }

    // The copy to the screen in a buffer of its own, so that only it waits for the screen's
    // image (vk-tight-sync); otherwise at the end of `main`.
    // An HDR screen is written by a compute pass, which the present's own buffer (waiting at the
    // transfer stage) does not cover: HDR frames record it at the end of `main`.
    const bool hdr = g->hdr.shown != hdr::Output::Sdr;

    const VkCommandBuffer own =
        render_opt::enabled(render_opt::Opt::VkTightSync) && !hdr ? present_cmd() : VK_NULL_HANDLE;
    VkCommandBuffer cmd = own != VK_NULL_HANDLE ? own : f.main;

    // HDR setup can fall back to the transfer graph before recording an encode.
    if (!hdr || !hdr_encode_into(cmd, index)) {
        record_screen_copy(cmd, index, composed);
    }

    // The frame's GPU-driven work recorded and everything handed to the queue; then the present,
    // which a driver may hold until the display or the GPU has room for another picture.
    std::optional<stats::Scope> step(std::in_place, "vulkan submit");

    const renderer::graph::PresentImage presentation{
        std::bit_cast<std::uint64_t>(g->swapchain),
        index,
        std::bit_cast<std::uint64_t>(g->rendered[index])
    };
    submit(f.acquired, g->rendered[index], false, own, presentation);
    step.emplace("vulkan queue present");
    queue_present(presentation);

    return true;
}

}  // namespace openrac::vk::detail

namespace openrac::vk {

#if defined(OPENRAC_IOS)
void restore_window_surface() {
    // A surface lost in the background is made again when the window comes back.
    if (active() && detail::g->window != nullptr) {
        detail::prepare_surface();
    }
}
#endif

namespace {

// Reads `image` back (four bytes a texel, rows as stored) into `out`, waiting for the GPU.
bool read_back(detail::Image& image, std::vector<std::uint8_t>& out) {
    using namespace detail;
    const auto bytes = static_cast<VkDeviceSize>(image.width) * image.height * 4;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    VmaAllocationInfo got{};

    // No buffer to read into.
    if (!check(
            vmaCreateBuffer(g->allocator, &info, &alloc, &buffer, &allocation, &got), "a read-back"
        )) {
        return false;
    }

    VkCommandBuffer cmd = cmd_for(&image, true);
    VkBufferImageCopy copy{};

    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent =
        {static_cast<std::uint32_t>(image.width), static_cast<std::uint32_t>(image.height), 1};

    // A read that cannot be recorded frees the buffer once this slot's fence has signalled.
    try {
        GraphImmediateWork::read_image(cmd, image, {buffer, 0, bytes}, copy);
    } catch (const std::runtime_error&) {
        defer([buffer, allocation] { vmaDestroyBuffer(g->allocator, buffer, allocation); });
        return false;
    }

    count_command(Command::Copy);
    flush_and_wait();
    vmaInvalidateAllocation(g->allocator, allocation, 0, VK_WHOLE_SIZE);
    const auto* from = static_cast<const std::uint8_t*>(got.pMappedData);

    out.assign(from, from + bytes);
    vmaDestroyBuffer(g->allocator, buffer, allocation);

    return true;
}

}  // namespace

bool test_present_paths(std::vector<std::uint8_t>& single, std::vector<std::uint8_t>& two_step) {
    using namespace detail;

    // Only a copy that waits can be drawn both ways.
    if (g == nullptr || !g->present_copy.pending) {
        return false;
    }

    end_rendering();
    const Format screen_format{VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4};
    const int width = g->default_width;
    const int height = g->default_height;
    const ImagePtr composed = make_image(screen_format, width, height, 1, VK_SAMPLE_COUNT_1_BIT);
    const ImagePtr copied = make_image(screen_format, width, height, 1, VK_SAMPLE_COUNT_1_BIT);

    // No stand-in images: nothing to compare.
    if (!composed || !copied) {
        return false;
    }

    const VkExtent2D extent{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
    const PendingPresent waiting = g->present_copy;
    VkCommandBuffer cmd = cmd_for(composed.get(), true);
    const auto recorded = record_composed(cmd, waiting, *composed, false, extent);

    // Temporary images may already be referenced by recorded barriers on failure.
    if (!recorded) {
        retire(composed);
        retire(copied);
        return false;
    }

    // The same copy again, the two-step way: into the default framebuffer, then into the image.
    make_present_copy();
    cmd = cmd_for(copied.get(), true);
    const auto copy = default_copy_region(*g->default_colour, extent);

    const auto copied_result =
        record_presentation_blit(cmd, g->default_colour, *copied, false, copy);

    // Temporary images may already be referenced by recorded barriers on failure.
    if (!copied_result) {
        retire(composed);
        retire(copied);
        return false;
    }

    const bool read = read_back(*composed, single) && read_back(*copied, two_step);

    retire(composed);
    retire(copied);

    return read;
}

}  // namespace openrac::vk

namespace openrac::vk {

PresentTiming present_timing() {
    using namespace detail;

    // No context: nothing presented.
    if (g == nullptr) {
        return {};
    }

    note_finished_presents(0);
    PresentTiming timing = g->present_seen;

    timing.supported = timing_on() && g->present_wait_enabled && g->swapchain != VK_NULL_HANDLE;

    return timing;
}

bool wait_for_present(std::chrono::nanoseconds timeout) {
    using namespace detail;
    const auto ns = static_cast<std::uint64_t>(std::max<std::int64_t>(timeout.count(), 0));

    return g != nullptr && note_finished_presents(ns);
}

}  // namespace openrac::vk
