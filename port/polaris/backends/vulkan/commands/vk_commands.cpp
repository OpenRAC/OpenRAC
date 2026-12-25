// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame's work for the rest of the backend (vk_internal.h): what waits for the frame's end, the
// two command buffers and the order between them, and the render target drawing goes to.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <stdexcept>
#include <utility>
#include <volk.h>

#include "common/crash.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/commands/render_passes.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/graph/graph_immediate_work.h"
#include "polaris/backends/vulkan/graph/graph_pipeline.h"
#include "polaris/backends/vulkan/graph/surface_batch.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

// Reports a terminal recording failure at the renderer's existing exception boundary.
void require_success(VkResult result, const char* operation) {
    // Continuing could submit invalid handles or wait for work that was never queued.
    if (!check(result, operation)) {
        // The global context may be gone during teardown; its state goes to the crash note and log.
        if (g) {
            const auto state = std::format(
                "Vulkan state: frame {}, slot {}, recording {}, queue family {}, swapchain {}x{}, "
                "submissions {}, validation errors {}",
                g->frame_count,
                g->frame,
                g->recording,
                g->family,
                g->swapchain_extent.width,
                g->swapchain_extent.height,
                g->submission.submits,
                g->validation_errors.load()
            );
            crash::note_vulkan(state);
            log::error("{}", state);
        }

        throw RecordingFailure(std::format("vulkan: {} failed ({})", operation, int(result)));
    }
}

namespace {

namespace render_opt = renderer::render_opt;

// The stages and accesses of what an image's layout is used for: what a barrier out of the layout
// waits for, and what a barrier into it makes wait (vk-tight-sync; docs/port/RENDER_PERF.md,
// "R-08", the table of barriers). A layout the backend does not use waits for everything.
struct LayoutScope {
    VkPipelineStageFlags stages;  // The stages that use the layout.
    VkAccessFlags accesses;       // The accesses those stages make.
};

// The scope of `layout`. The shader stages are the vertex, fragment and compute ones (a texture is
// sampled by each); a depth image is loaded in the early tests, stored in the late ones and
// resolved where colour is written.
LayoutScope scope_of(VkImageLayout layout) {
    constexpr VkPipelineStageFlags kShaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                              | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                              | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    constexpr VkPipelineStageFlags kDepthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
                                                  | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                                                  | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr VkAccessFlags kDepthAccess =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    constexpr VkAccessFlags kColourAccess =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    // Each layout the backend uses has its own scope; the rest fall back to everything.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the layouts the backend never uses share the default
    switch (layout) {
        // Nothing to wait for: the contents are not kept.
        case VK_IMAGE_LAYOUT_UNDEFINED:
            return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            return {kShaders, VK_ACCESS_SHADER_READ_BIT};
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, kColourAccess};
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            return {kDepthStages, kDepthAccess | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
        // Any other: everything, the reference path's scope.
        default:
            return {
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
            };
    }
}

// ---- Where drawing goes ----

// Returns the image of `texture`, else of `renderbuffer`, else null.
Image* image_of(unsigned texture, unsigned renderbuffer) {
    // A texture with an image wins over a renderbuffer.
    if (const Texture* t = g->textures.find(texture); t != nullptr && t->image) {
        return t->image.get();
    }

    // Then a renderbuffer with an image.
    if (const Renderbuffer* r = g->renderbuffers.find(renderbuffer); r != nullptr && r->image) {
        return r->image.get();
    }

    return nullptr;
}

// Which aspects a pass begins by clearing.
struct Clear {
    bool colour = false, depth = false, stencil = false;
};

// Returns the depth and stencil aspect bits for the aspects named true.
VkImageAspectFlags depth_aspects(bool depth, bool stencil) {
    return (depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
}

// Notes that the open pass drew colour into `target`, so its colour is not let go.
void note_colour_write(const Target& target) {
    g->pass.used_colour = true;
    g->pass.drop_colour = 0;

    // A deferred pass marks its images at its end; a direct one marks them now.
    if (target.colour && !g->pass.deferred) {
        target.colour->discarded &= ~VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

// Notes that the open pass wrote the `aspects` of `target`'s depth image, so they are not let go.
void note_depth_write(const Target& target, VkImageAspectFlags aspects) {
    // Nothing to note without a depth image or written aspects.
    if (target.depth && aspects) {
        auto& pass = g->pass;

        pass.written_depth |= aspects;
        pass.drop_depth &= ~aspects;

        // A deferred pass marks its images at its end; a direct one marks them now.
        if (!pass.deferred) {
            target.depth->discarded &= ~aspects;
        }
    }
}

// The garbage test_poison_discards writes over discarded data: every colour channel at its top,
// depth at the near plane and a stencil pattern, none of them what a pass of the port clears to.
constexpr VkClearColorValue kPoisonColour = {{1.0f, 1.0f, 1.0f, 1.0f}};
constexpr VkClearDepthStencilValue kPoisonDepth = {0.0f, 0xA5};

// Overwrites the `aspects` of `image` with the poison, outside any pass, in `main` (the order of
// the reads a later pass makes). Only for test_poison_discards.
void poison(Image& image, VkImageAspectFlags aspects) {
    VkCommandBuffer cmd = cmd_for(&image, true);

    // An image with one level and layer is moved to the clear's layout here; a tracked one is moved
    // by the clear itself.
    if (!tracks_subresources(image)) {
        barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }

    const VkImageSubresourceRange range = {aspects, 0, 1, 0, 1};

    // A colour image, or the depth and stencil one.
    if ((aspects & VK_IMAGE_ASPECT_COLOR_BIT) != 0) {
        GraphImmediateWork::clear_image(cmd, image, range, kPoisonColour);
    } else {
        GraphImmediateWork::clear_image(cmd, image, range, {}, kPoisonDepth);
    }

    count_command(Command::Copy);
}

// Notes that `aspects` of `image` hold nothing worth keeping, and with the poison on, makes them
// garbage at once. Called once the pass that drew into them has ended, or outside any pass.
void mark_discarded(Image& image, VkImageAspectFlags aspects) {
    // Nothing let go: the image keeps what it holds.
    if (aspects == 0) {
        return;
    }

    // The poison's clear moves the image to a transfer layout, which barrier counts as a write.
    if (g->poison_discards) {
        poison(image, aspects);
    }

    image.discarded |= aspects;
    discard_image_contents(image, {static_cast<renderer::graph::Aspect>(aspects)});
}

// The load operation of one aspect of an attachment: a clear the pass began with, nothing for
// contents that were let go (the poison's clear under test_poison_discards), else a load.
VkAttachmentLoadOp load_op(const Image& image, VkImageAspectFlags aspect, bool cleared) {
    // The clear the pass began with comes first: it overwrites whatever was there.
    if (cleared) {
        return VK_ATTACHMENT_LOAD_OP_CLEAR;
    }

    // Let go: no load, or under test the poison, so that a pass that reads it differs.
    if ((image.discarded & aspect) != 0) {
        return g->poison_discards ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    }

    return VK_ATTACHMENT_LOAD_OP_LOAD;
}

// The secondary command buffer for this recording's next deferred pass into `t`, begun to
// continue a pass of `t`'s formats and samples. Allocated from the frame's pool the first time.
VkCommandBuffer secondary_for(const Target& t) {
    Frame& f = frame();

    // A buffer of an earlier recording of this slot, reset with the pool, or a new one.
    if (f.secondary_at == f.secondaries.size()) {
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

        alloc.commandPool = f.pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        alloc.commandBufferCount = 1;
        VkCommandBuffer made = VK_NULL_HANDLE;

        // No secondary buffer: the caller records the pass directly.
        if (!check(vkAllocateCommandBuffers(g->device, &alloc, &made), "a secondary buffer")) {
            return VK_NULL_HANDLE;
        }

        f.secondaries.push_back(made);
    }

    VkCommandBuffer cmd = f.secondaries[f.secondary_at++];
    const VkFormat colour = t.colour != nullptr ? t.colour->format : VK_FORMAT_UNDEFINED;

    VkCommandBufferInheritanceRenderingInfo rendering{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO
    };
    rendering.colorAttachmentCount = t.colour != nullptr ? 1 : 0;
    rendering.pColorAttachmentFormats = &colour;
    rendering.depthAttachmentFormat = t.depth != nullptr ? t.depth->format : VK_FORMAT_UNDEFINED;
    rendering.stencilAttachmentFormat =
        t.depth != nullptr && has_stencil(t.depth->format) ? t.depth->format : VK_FORMAT_UNDEFINED;
    rendering.rasterizationSamples = t.samples;
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};

    // The formats, or a render pass object of them.
    if (g->dynamic_rendering) {
        inheritance.pNext = &rendering;
    } else {
        inheritance.renderPass =
            compatible_render_pass(colour, rendering.depthAttachmentFormat, t.samples);
    }

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};

    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
                  | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    begin.pInheritanceInfo = &inheritance;
    vkBeginCommandBuffer(cmd, &begin);

    return cmd;
}

// Moves `t`'s attachments into their layouts for drawing, in `cmd` before the pass.
void attachment_barriers(VkCommandBuffer cmd, const Target& t) {
    // The colour image, also when it is in that layout already: an earlier pass's writes are done.
    if (t.colour != nullptr) {
        t.colour->touched = g->recording;
        barrier(cmd, *t.colour, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }

    // The depth and stencil image.
    if (t.depth != nullptr) {
        t.depth->touched = g->recording;
        barrier(cmd, *t.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    }
}

// Sets `depth`, and `stencil` where the format has stencil, to `t`'s depth image, loaded unless
// `clear` clears it, and names them in `info`.
void direct_depth_attachment(
    const Target& t,
    const Clear& clear,
    VkRenderingAttachmentInfo& depth,
    VkRenderingAttachmentInfo& stencil,
    VkRenderingInfo& info
) {
    const State& s = g->state;

    depth.imageView = attachment_view(*t.depth);
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp = clear.depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {s.clear_depth, static_cast<std::uint32_t>(s.clear_stencil)};
    info.pDepthAttachment = &depth;

    // A depth format with stencil gets a stencil attachment on the same view.
    if (has_stencil(t.depth->format)) {
        stencil = depth;
        stencil.loadOp = clear.stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        info.pStencilAttachment = &stencil;
    }

    // One image holds both aspects: read in when either is kept.
    const bool kept = !clear.depth || (has_stencil(t.depth->format) && !clear.stencil);

    count_attachment(*t.depth, info.renderArea.extent, kept, true);
}

// Begins rendering into `t` as recording goes, the reference path: every attachment stored, and
// loaded unless `clear` clears it.
void begin_direct(const Target& t, const Clear& clear) {
    VkCommandBuffer cmd = frame().main;
    VkRenderingAttachmentInfo colour{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};

    info.renderArea =
        {{0, 0}, {static_cast<std::uint32_t>(t.width), static_cast<std::uint32_t>(t.height)}};
    info.layerCount = 1;
    const State& s = g->state;
    const VkExtent2D area = info.renderArea.extent;

    attachment_barriers(cmd, t);

    // The colour attachment, loaded unless the pass clears it.
    if (t.colour != nullptr) {
        colour.imageView = attachment_view(*t.colour);
        colour.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colour.loadOp = clear.colour ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        colour.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::memcpy(colour.clearValue.color.float32, s.clear_colour, sizeof s.clear_colour);
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &colour;
        count_attachment(*t.colour, area, !clear.colour, true);
    }

    // The depth attachment, loaded unless the pass clears it.
    if (t.depth != nullptr) {
        direct_depth_attachment(t, clear, depth, stencil, info);
    }

    NativeCommandEncoder{cmd}.begin_rendering(&info);
    count_render_pass();
    g->pass = OpenPass{};

    // A clear the pass began with counts as a colour write.
    if (clear.colour) {
        note_colour_write(t);
    }

    note_depth_write(t, depth_aspects(clear.depth, clear.stencil));
}

// Begins a pass into `t` whose load and store operations wait for its end (attachment-discard):
// the barriers go into `main` now, and `main` points at a secondary buffer until end_rendering.
// False when no secondary buffer can be had, and nothing is begun.
bool begin_deferred(const Target& t, const Clear& clear) {
    Frame& f = frame();
    const bool taped = g->quirks.pass_tape && render_opt::enabled(render_opt::Opt::VkPassTape);
    const VkCommandBuffer secondary = taped ? f.tape.handle() : secondary_for(t);

    // No buffer to defer into: the pass is recorded directly.
    if (secondary == VK_NULL_HANDLE) {
        return false;
    }

    const State& s = g->state;

    attachment_barriers(f.main, t);
    OpenPass& pass = g->pass;

    pass = OpenPass{};
    pass.deferred = true;
    pass.taped = taped;
    pass.primary = f.main;
    pass.clear_colour = clear.colour;
    pass.clear_depth = clear.depth;
    pass.clear_stencil = clear.stencil;
    std::memcpy(pass.colour_value.float32, s.clear_colour, sizeof s.clear_colour);
    pass.depth_value = {s.clear_depth, static_cast<std::uint32_t>(s.clear_stencil)};
    pass.commands_at_begin = commands_recorded(g->submission);

    // A clear the pass begins with clears all of the target: its render area is all of it.
    if (clear.colour || clear.depth || clear.stencil) {
        touch_area(
            t, {{0, 0}, {static_cast<std::uint32_t>(t.width), static_cast<std::uint32_t>(t.height)}}
        );
    }

    f.main = secondary;

    return true;
}

// The store operation of an aspect the open pass may have let go (`dropped`).
VkAttachmentStoreOp store_op(VkImageAspectFlags dropped, VkImageAspectFlags aspect) {
    return (dropped & aspect) != 0 ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                   : VK_ATTACHMENT_STORE_OP_STORE;
}

// The attachments and rendering info a deferred pass begins with, and the aspects it begins
// cleared. The info points into the attachments, so this stays where it was made.
struct DeferredBegin {
    VkRenderingAttachmentInfo colour{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    bool clear_colour = false;   // The colour begins cleared.
    bool clear_depth = false;    // The depth begins cleared.
    bool clear_stencil = false;  // The stencil begins cleared.
};

// Narrows `d`'s render area to the rectangle the pass's draws and clears touched
// (pass-render-area); a clear that came first and covers all of it makes the pass begin cleared
// instead of loading. That clear is still in the pass's buffer, so the value the pass begins
// with is not seen.
void deferred_render_area(const OpenPass& pass, DeferredBegin& d) {
    d.info.renderArea =
        {{pass.x0, pass.y0},
         {static_cast<std::uint32_t>(pass.x1 - pass.x0),
          static_cast<std::uint32_t>(pass.y1 - pass.y0)}};
    const VkRect2D& r = pass.first_rect;

    const bool covers = pass.first_clear && r.offset.x == pass.x0 && r.offset.y == pass.y0
                        && r.extent.width == d.info.renderArea.extent.width
                        && r.extent.height == d.info.renderArea.extent.height;

    // The aspects that first clear cleared.
    if (covers) {
        d.clear_colour = d.clear_colour || pass.first_colour_cleared;
        d.clear_depth = d.clear_depth || pass.first_depth_cleared;
        d.clear_stencil = d.clear_stencil || pass.first_stencil_cleared;
    }
}

// Sets `d`'s colour attachment to `t`'s colour image: cleared, not loaded or loaded; stored
// unless let go; resolved into the image a blit asked for. `untouched` keeps what it held.
void deferred_colour(
    const Target& t, const OpenPass& pass, DeferredBegin& d, bool untouched, VkCommandBuffer main
) {
    VkRenderingAttachmentInfo& colour = d.colour;
    const VkExtent2D area = d.info.renderArea.extent;

    colour.imageView = attachment_view(*t.colour);
    colour.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    d.info.colorAttachmentCount = 1;
    d.info.pColorAttachments = &colour;

    // Untouched: neither loaded nor stored.
    if (untouched) {
        colour.loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT;
        colour.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
        return;
    }

    colour.loadOp = load_op(*t.colour, VK_IMAGE_ASPECT_COLOR_BIT, d.clear_colour);
    colour.storeOp = store_op(pass.drop_colour, VK_IMAGE_ASPECT_COLOR_BIT);
    // A pass's own clear keeps its value; a load of let-go data under test is the poison.
    colour.clearValue.color =
        d.clear_colour || !g->poison_discards ? pass.colour_value : kPoisonColour;
    count_attachment(
        *t.colour,
        area,
        colour.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD,
        colour.storeOp == VK_ATTACHMENT_STORE_OP_STORE
    );

    // The samples averaged into the image a blit asked for, as each tile is written out.
    if (Image* resolved = pass.resolve_colour; resolved != nullptr) {
        barrier(main, *resolved, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        colour.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        colour.resolveImageView = attachment_view(*resolved);
        colour.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        count_attachment(*resolved, area, false, true);
        resolved->discarded = 0;
        resolved->touched = g->recording;
    }
}

// Sets `d`'s depth, and stencil where the format has it, to `t`'s depth image as the pass left
// it: each aspect's operations of its own, counted once.
void deferred_depth_used(const Target& t, const OpenPass& pass, DeferredBegin& d) {
    VkRenderingAttachmentInfo& depth = d.depth;
    VkRenderingAttachmentInfo& stencil = d.stencil;

    depth.loadOp = load_op(*t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, d.clear_depth);
    depth.storeOp = store_op(pass.drop_depth, VK_IMAGE_ASPECT_DEPTH_BIT);
    depth.clearValue.depthStencil = pass.depth_value;

    // A load of let-go depth under test is cleared to the poison rather than to the value.
    if (g->poison_discards && !d.clear_depth) {
        depth.clearValue.depthStencil.depth = kPoisonDepth.depth;
    }

    bool loaded = depth.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
    bool stored = depth.storeOp == VK_ATTACHMENT_STORE_OP_STORE;

    // The stencil aspect of the same image.
    if (has_stencil(t.depth->format)) {
        stencil = depth;
        stencil.loadOp = load_op(*t.depth, VK_IMAGE_ASPECT_STENCIL_BIT, d.clear_stencil);
        stencil.storeOp = store_op(pass.drop_depth, VK_IMAGE_ASPECT_STENCIL_BIT);

        // The same for let-go stencil.
        if (g->poison_discards && !d.clear_stencil) {
            stencil.clearValue.depthStencil.stencil = kPoisonDepth.stencil;
        }

        d.info.pStencilAttachment = &stencil;
        loaded = loaded || stencil.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
        stored = stored || stencil.storeOp == VK_ATTACHMENT_STORE_OP_STORE;
    }

    // One image holds both aspects: read in when either is loaded, written when either is.
    count_attachment(*t.depth, d.info.renderArea.extent, loaded, stored);
}

// Sets `d`'s depth and stencil attachments to `t`'s depth image. `untouched` keeps what it held.
void deferred_depth(const Target& t, const OpenPass& pass, DeferredBegin& d, bool untouched) {
    d.depth.imageView = attachment_view(*t.depth);
    d.depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    d.info.pDepthAttachment = &d.depth;

    // Used: the operations the pass's draws and clears call for.
    if (!untouched) {
        deferred_depth_used(t, pass, d);
        return;
    }

    d.depth.loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT;
    d.depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;

    // The stencil aspect of the same image, alike.
    if (has_stencil(t.depth->format)) {
        d.stencil = d.depth;
        d.info.pStencilAttachment = &d.stencil;
    }
}

// Marks what the ended pass `ended` into `t` wrote as whole again, and what it let go as holding
// nothing (or the poison).
void mark_deferred_written(const Target& t, const OpenPass& ended, const DeferredBegin& d) {
    // The colour image.
    if (t.colour != nullptr) {
        // A colour the pass cleared or drew into holds data again.
        if (d.clear_colour || ended.used_colour) {
            t.colour->discarded &= ~VK_IMAGE_ASPECT_COLOR_BIT;
        }

        mark_discarded(*t.colour, ended.drop_colour);
    }

    // The same for the depth and stencil image.
    if (t.depth != nullptr) {
        const auto written = ended.written_depth | depth_aspects(d.clear_depth, d.clear_stencil);

        t.depth->discarded &= ~written;
        mark_discarded(*t.depth, ended.drop_depth);
    }
}

// Sets `d`'s attachments for the pass ending into `t`: an attachment no draw or clear of the pass
// touched keeps what it held, unread and unwritten (attachment-untouched; it stays as let go as it
// was).
void deferred_attachments(
    const Target& t, const OpenPass& pass, DeferredBegin& d, VkCommandBuffer main
) {
    const bool untouched_ops =
        g->load_store_none && render_opt::enabled(render_opt::Opt::AttachmentUntouched);
    const bool colour_untouched =
        untouched_ops && !d.clear_colour && !pass.used_colour && pass.resolve_colour == nullptr;
    const bool depth_untouched =
        untouched_ops && !d.clear_depth && !d.clear_stencil && !pass.used_depth;

    // The colour attachment.
    if (t.colour != nullptr) {
        deferred_colour(t, pass, d, colour_untouched, main);
    }

    // The depth and stencil image.
    if (t.depth != nullptr) {
        deferred_depth(t, pass, d, depth_untouched);
    }
}

// Ends the deferred pass into `t`: begins it in the frame's `main` with its operations chosen
// now (a let-go aspect not stored, a discarded one not loaded), runs its secondary buffer or
// records its tape, and ends it. The images then know which of their aspects hold nothing.
void end_deferred(const Target& t) {
    Frame& f = frame();
    OpenPass& pass = g->pass;
    const VkCommandBuffer secondary = f.main;

    // A secondary buffer is finished; a tape's commands are recorded below.
    if (!pass.taped) {
        vkEndCommandBuffer(secondary);
    }

    f.main = pass.primary;
    DeferredBegin d;

    d.info.flags = pass.taped ? 0 : VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
    d.info.renderArea =
        {{0, 0}, {static_cast<std::uint32_t>(t.width), static_cast<std::uint32_t>(t.height)}};
    d.info.layerCount = 1;
    d.clear_colour = pass.clear_colour;
    d.clear_depth = pass.clear_depth;
    d.clear_stencil = pass.clear_stencil;

    // Only the rectangle the draws and clears touched is loaded and stored (pass-render-area).
    if (pass.touched && render_opt::enabled(render_opt::Opt::PassRenderArea)) {
        deferred_render_area(pass, d);
    }

    deferred_attachments(t, pass, d, f.main);
    NativeCommandEncoder{f.main}.begin_rendering(&d.info);
    count_render_pass();

    // The pass's commands, from its tape or its secondary buffer.
    if (pass.taped) {
        f.tape.replay(f.main);
    } else {
        NativeCommandEncoder{f.main}.execute_commands(1, &secondary);
        count_command(Command::Other);
    }

    NativeCommandEncoder{f.main}.end_rendering();
    count_command(Command::RenderPass);
    const OpenPass ended = pass;

    pass = OpenPass{};
    mark_deferred_written(t, ended, d);
}

// Ends any open pass and begins one into `t`, clearing the aspects `clear` names.
void begin_rendering(const Target& t, const Clear& clear) {
    end_rendering(PassEnd::Target);

    // Choose operations at the pass's end; record directly if deferred setup fails.
    if (!begin_deferred(t, clear)) {
        begin_direct(t, clear);
    }

    // What the pass draws into is no plain texture from now on.
    for (Image* image : {t.colour, t.depth}) {
        if (image != nullptr) {
            image->pass_written = true;
        }
    }

    ++draw_state_changes.state;
    g->rendering = true;
    g->rendering_target = t;
    g->bound_pipeline = VK_NULL_HANDLE;

    // A new pass trusts nothing recorded before it (RecordedState): more than Vulkan asks.
    g->recorded.forget();
}

}  // namespace

// ---- The render counters ----

void count_attachment(const Image& image, VkExtent2D area, bool load, bool store) {
    const std::uint64_t bytes = std::uint64_t{area.width} * area.height
                                * static_cast<std::uint64_t>(texel_bytes(image.format))
                                * static_cast<std::uint64_t>(image.samples);

    // Kept from before the pass: read from memory into the GPU's attachment storage.
    if (load) {
        g->submission.attachment_load_bytes += bytes;
    }

    // Kept after the pass: written back to memory.
    if (store) {
        g->submission.attachment_store_bytes += bytes;
    }
}

void gpu_flush_draws() {
    auto& gpu = g->gpu;

    // No indirect draws are waiting to be recorded.
    if (!gpu.pending_count) {
        return;
    }

    record_pipeline_command(
        frame().main,
        renderer::graph::DrawIndexedIndirect{gpu.pending_offset, gpu.pending_count, 20},
        gpu.pending_arguments,
        gpu.pending_argument_range
    );
    count_command(Command::Draw);
    ++g->measures.native_draws;
    ++gpu.indirect_calls;
    gpu.pending_count = 0;
}

void defer(std::function<void()> f) {
    frame().lifetime.retire(std::move(f));
}

void destroy_image_now(Image& image) {
    // Each cached view goes first, then the attachment view, then the image and its memory.
    for (auto& [key, view] : image.views) {
        vkDestroyImageView(g->device, view, nullptr);
    }

    // Images used as attachments have their own view.
    if (image.attachment != VK_NULL_HANDLE) {
        forget_attachment(image.attachment);
        vkDestroyImageView(g->device, image.attachment, nullptr);
    }

    // An image that was never made has no memory to free.
    if (image.image != VK_NULL_HANDLE) {
        vmaDestroyImage(g->allocator, image.image, image.allocation);
    }

    image = Image{};
}

void retire(ImagePtr image) {
    // The image goes once the frame's work that may still use it is done.
    if (image) {
        defer([image]() mutable { image.reset(); });
    }
}

void count_where(std::string_view event, std::string_view suffix) {
    const auto section = stats::open_section();
    auto& key = g->where_key;

    key.assign(event);
    key.append(suffix).append(" in ").append(section.empty() ? "frame" : section);
    g->where[key] += 1.0;
}

void end_rendering(PassEnd why) {
    gpu_flush_draws();

    // Only an open pass is ended.
    if (g->rendering) {
        // The reason the pass ended is counted when stats are on. kWhy follows PassEnd's order.
        if (stats::enabled()) {
            constexpr std::array<std::string_view, 12> kWhy = {
                "vk_pass_end target",
                "vk_pass_end copy",
                "vk_pass_end sample",
                "vk_pass_end compute",
                "vk_pass_end barrier",
                "vk_pass_end submit",
                "vk_pass_end present",
                "vk_pass_end timing",
                "vk_pass_end graph",
                "vk_pass_end import",
                "vk_pass_end replay",
                "vk_pass_end other",
            };
            count_where(kWhy[static_cast<std::size_t>(why)]);
        }

        // Not rendering from here on: the poison of a deferred pass's end records outside it.
        g->rendering = false;
        g->bound_pipeline = VK_NULL_HANDLE;

        // A deferred pass ends with its operations chosen; a direct one as it was begun.
        if (g->pass.deferred) {
            end_deferred(g->rendering_target);

            // A secondary buffer leaves the state of the buffer that ran it undefined.
            g->recorded.forget();
        } else {
            NativeCommandEncoder{frame().main}.end_rendering();
            count_command(Command::RenderPass);
        }
    }
}

BufferWritesBarrier buffer_writes_barrier() {
    constexpr VkPipelineStageFlags kReaders =
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
        | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
        | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    // Buffers are written by compute shaders and copies alone (the R-08 table). The reference
    // path: every stage.
    const VkPipelineStageFlags writers =
        render_opt::enabled(render_opt::Opt::VkTightSync)
            ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT
            : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkMemoryBarrier writes{VK_STRUCTURE_TYPE_MEMORY_BARRIER};

    writes.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    writes.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT
                           | VK_ACCESS_INDIRECT_COMMAND_READ_BIT
                           | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT
                           | VK_ACCESS_TRANSFER_READ_BIT;

    return {writes, writers, kReaders};
}

void end_rendering_for(const Image* image) {
    // End the open pass when it draws into `image`.
    if (g->rendering
        && (g->rendering_target.colour == image || g->rendering_target.depth == image)) {
        end_rendering(PassEnd::Import);
    }
}

VkCommandBuffer cmd_for(Image* image, bool force_main) {
    const Frame& f = frame();

    // An image this recording has not touched yet can be written in the upload buffer, ahead of
    // `main`.
    if (!force_main && image != nullptr && image->touched != g->recording) {
        return upload_cmd();
    }

    end_rendering(PassEnd::Copy);

    // Mark the image as touched in this recording, so later work on it goes to `main`.
    if (image != nullptr) {
        image->touched = g->recording;
    }

    return f.main;
}

namespace {

// Calls `transition(old, first mip, mip count, layer, 1)` for each run of `image`'s mips, layer by
// layer, that share one layout.
template <class Transition>
void transition_runs(const Image& image, const Transition& transition) {
    namespace graph = renderer::graph;

    const auto aspect =
        image.aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? graph::Aspect::Depth : graph::Aspect::Colour;
    const auto levels = static_cast<unsigned>(image.levels);

    // Walk each layer's mips in runs that share one layout.
    for (unsigned layer = 0; layer < image.layers; ++layer) {
        // The loop's step is inside: each pass takes one run of mips.
        for (unsigned mip = 0; mip < levels;) {
            const auto old = image_contents(image, aspect, mip, layer).state.layout;
            const unsigned first = mip++;

            // Extend the run while the next mip has the same layout.
            while (mip < levels && image_contents(image, aspect, mip, layer).state.layout == old) {
                ++mip;
            }

            transition(layout_of(old), first, mip - first, layer, 1);
        }
    }
}

// Records that `image` is now in layout `to`: an image with more than one mip or layer keeps its
// state per subresource; others keep one layout.
void keep_layout(Image& image, VkImageLayout to) {
    // Per subresource, through the graph's state.
    if (tracks_subresources(image)) {
        const auto state = imported_state(to);

        // A layout with no graph state cannot be tracked.
        if (!state) {
            throw std::runtime_error(state.error().message);
        }

        set_whole_image_state(image, *state);
    } else {
        image.layout = to;
    }
}

}  // namespace

void barrier(VkCommandBuffer cmd, Image& image, VkImageLayout to) {
    const PendingPresent& waiting = g->present_copy;

    const bool reads_only = to == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                            || to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // The bars' picture stays ready to be copied from while their copies wait.
    const bool bars_moved =
        &image == waiting.bars.get() && to != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    // The default framebuffer used, or a picture written: the copy that waits comes first.
    if (waiting.pending
        && (&image == g->default_colour.get() || (&image == waiting.source.get() && !reads_only)
            || bars_moved)) {
        make_present_copy();
    }

    // The old layout's use waits; the new one's waits for it. The reference path: everything.
    const bool tight = render_opt::enabled(render_opt::Opt::VkTightSync);
    const LayoutScope all = scope_of(VK_IMAGE_LAYOUT_MAX_ENUM);
    const LayoutScope into = tight ? scope_of(to) : all;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};

    b.dstAccessMask = into.accesses;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image.image;
    const auto transition =
        [&](VkImageLayout old, unsigned mip, unsigned count, unsigned layer, unsigned layers) {
            const LayoutScope from = tight ? scope_of(old) : all;
            b.srcAccessMask = from.accesses;
            b.oldLayout = old;
            b.subresourceRange = {image.aspect, mip, count, layer, layers};
            NativeCommandEncoder{cmd}
                .pipeline_barrier(from.stages, into.stages, 0, 0, nullptr, 0, nullptr, 1, &b);
            count_barrier(from.stages, into.stages, "image layout");
        };

    // An image with one layout moves as a whole; otherwise each run of mips with the same layout
    // moves on its own.
    if (image.layout != VK_IMAGE_LAYOUT_MAX_ENUM) {
        transition(image.layout, 0, VK_REMAINING_MIP_LEVELS, 0, image.layers);
    } else {
        transition_runs(image, transition);
    }

    keep_layout(image, to);
}

// ---- Where drawing goes ----

Target target_of(unsigned name) {
    Target t;

    // Name 0 is the default framebuffer; any other is looked up as a framebuffer object.
    if (name == 0) {
        t.colour = g->default_colour.get();
        t.depth = g->default_depth_detached ? nullptr : g->default_depth.get();
    } else if (const Framebuffer* fb = g->framebuffers.find(name)) {
        t.colour = image_of(fb->colour_texture, fb->colour_renderbuffer);
        t.depth = image_of(fb->depth_texture, fb->depth_renderbuffer);
    }

    // The size and samples come from the colour image, else from the depth one.
    if (const Image* any = t.colour != nullptr ? t.colour : t.depth) {
        t.width = any->width;
        t.height = any->height;
        t.samples = any->samples;
    }

    return t;
}

void touch_area(const Target& t, const VkRect2D& rect) {
    const int x0 = std::clamp(rect.offset.x, 0, t.width);
    const int y0 = std::clamp(rect.offset.y, 0, t.height);
    const int x1 = std::clamp(rect.offset.x + static_cast<int>(rect.extent.width), x0, t.width);
    const int y1 = std::clamp(rect.offset.y + static_cast<int>(rect.extent.height), y0, t.height);

    // An empty rectangle touches nothing.
    if (x0 == x1 || y0 == y1) {
        return;
    }

    OpenPass& pass = g->pass;

    // The first rectangle, or the one that holds it and the rest.
    if (!pass.touched) {
        pass.touched = true;
        pass.x0 = x0;
        pass.y0 = y0;
        pass.x1 = x1;
        pass.y1 = y1;
    } else {
        pass.x0 = std::min(pass.x0, x0);
        pass.y0 = std::min(pass.y0, y0);
        pass.x1 = std::max(pass.x1, x1);
        pass.y1 = std::max(pass.y1, y1);
    }
}

void ensure_rendering(const Target& t, bool draw) {
    // Begin a pass when none is open or the open one draws somewhere else.
    if (!g->rendering || !(g->rendering_target == t)) {
        begin_rendering(t, Clear{});
    }

    // Where a draw may write: each indexed viewport, its own scissor, or else the scissor. A
    // clear names its own rectangle.
    if (draw && g->indexed_viewports.empty()) {
        touch_area(t, scissor_rect(t));
    } else if (draw) {
        // Each indexed viewport may be written, so each one is added.
        for (const auto& r : g->indexed_viewports) {
            touch_area(
                t,
                {{r[0], r[1]},
                 {static_cast<std::uint32_t>(std::max(r[2], 0)),
                  static_cast<std::uint32_t>(std::max(r[3], 0))}}
            );
        }
    }

    // Only a draw writes; a clear marks its own aspects.
    if (draw) {
        // A draw after drop() keeps the aspects it can write.
        const State& s = g->state;

        // A colour mask with any channel on writes colour.
        if (s.colour_mask[0] || s.colour_mask[1] || s.colour_mask[2] || s.colour_mask[3]) {
            note_colour_write(t);
        }

        g->pass.used_depth |= s.depth_test || s.stencil_test;
        const bool writes_stencil = s.stencil_test && (s.stencil_write_mask & 0xff)
                                    && (s.stencil_front.writes() || s.stencil_back.writes());
        note_depth_write(t, depth_aspects(s.depth_test && s.depth_mask, writes_stencil));
    }
}

bool drop_clear_pass(VkClearColorValue& clear) {
    const OpenPass& pass = g->pass;
    const bool clear_only = pass.clear_colour && !pass.clear_depth && !pass.clear_stencil;

    // Only a deferred pass into the default framebuffer that cleared its colour and holds nothing.
    if (!g->rendering || !pass.deferred || g->rendering_target.colour != g->default_colour.get()
        || !clear_only || commands_recorded(g->submission) != pass.commands_at_begin) {
        return false;
    }

    Frame& f = frame();

    // The pass is dropped unrun: a tape forgets its commands, a secondary buffer is finished.
    if (pass.taped) {
        f.tape.clear();
    } else {
        vkEndCommandBuffer(f.main);
    }

    f.main = pass.primary;
    clear = pass.colour_value;
    g->pass = OpenPass{};
    g->rendering = false;
    g->bound_pipeline = VK_NULL_HANDLE;
    g->recorded.forget();

    return true;
}

void discard_attachments(const Target& t, bool colour, VkImageAspectFlags depth) {
    const bool open = g->rendering && g->pass.deferred;

    // The colour image: not stored by the open pass on it, or not loaded by the next one.
    if (t.colour != nullptr && colour) {
        // The pass drawing into it lets it go at its end; any other is done with it already.
        if (open && g->rendering_target.colour == t.colour) {
            g->pass.drop_colour |= VK_IMAGE_ASPECT_COLOR_BIT;
        } else {
            mark_discarded(*t.colour, VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }

    const VkImageAspectFlags aspects =
        t.depth != nullptr ? depth & t.depth->aspect : VkImageAspectFlags{0};

    // The depth and stencil image, the aspects it has of those asked.
    if (aspects != 0) {
        // The same choice as for the colour image.
        if (open && g->rendering_target.depth == t.depth) {
            g->pass.drop_depth |= aspects;
        } else {
            mark_discarded(*t.depth, aspects);
        }
    }
}

VkRect2D scissor_rect(const Target& t) {
    const State& s = g->state;
    int x0 = 0;
    int y0 = 0;
    int x1 = t.width;
    int y1 = t.height;

    // The scissor, when on, narrows the area to its rectangle inside the target.
    if (s.scissor_test) {
        x0 = std::clamp(s.scissor[0], 0, t.width);
        y0 = std::clamp(s.scissor[1], 0, t.height);
        x1 = std::clamp(s.scissor[0] + std::max(s.scissor[2], 0), x0, t.width);
        y1 = std::clamp(s.scissor[1] + std::max(s.scissor[3], 0), y0, t.height);
    }

    return {{x0, y0}, {static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0)}};
}

namespace {

// The pictures of `t` that a clear of `what` clears: those the write masks leave writable.
Clear clear_of(const Target& t, VkImageAspectFlags what) {
    const State& s = g->state;
    Clear c;

    c.colour = t.colour != nullptr && (what & VK_IMAGE_ASPECT_COLOR_BIT) != 0
               && (s.colour_mask[0] || s.colour_mask[1] || s.colour_mask[2] || s.colour_mask[3]);
    c.depth = t.depth != nullptr && (what & VK_IMAGE_ASPECT_DEPTH_BIT) != 0 && s.depth_mask;
    c.stencil = t.depth != nullptr && has_stencil(t.depth->format)
                && (what & VK_IMAGE_ASPECT_STENCIL_BIT) != 0 && (s.stencil_write_mask & 0xFF) != 0;

    return c;
}

// Records the clear `c` of `rect` in `t` inside the open pass, noting it for the pass.
void clear_in_pass(const Target& t, const Clear& c, const VkRect2D& rect) {
    const State& s = g->state;
    // Nothing drawn or cleared in the pass yet: this clear may stand for loading the area.
    const bool first = !g->rendering || !(g->rendering_target == t) || !g->pass.touched;

    ensure_rendering(t, false);

    // Kept for end_deferred, which knows the pass's area only at its end.
    if (first && g->pass.deferred) {
        OpenPass& pass = g->pass;

        pass.first_clear = true;
        pass.first_colour_cleared = c.colour;
        pass.first_depth_cleared = c.depth;
        pass.first_stencil_cleared = c.stencil;
        pass.first_rect = rect;
    }

    touch_area(t, rect);

    // A colour clear counts as a colour write for the pass.
    if (c.colour) {
        note_colour_write(t);
    }

    g->pass.used_depth |= c.depth || c.stencil;
    note_depth_write(t, depth_aspects(c.depth, c.stencil));
    std::array<VkClearAttachment, 2> attachments{};
    std::uint32_t n = 0;

    // The colour attachment's clear value, when colour is cleared.
    if (c.colour) {
        attachments[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachments[n].colorAttachment = 0;
        std::memcpy(attachments[n].clearValue.color.float32, s.clear_colour, sizeof s.clear_colour);
        ++n;
    }

    // One entry clears depth and stencil together, with the aspects asked.
    if (c.depth || c.stencil) {
        attachments[n].aspectMask = (c.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
                                    | (c.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        attachments[n]
            .clearValue.depthStencil = {s.clear_depth, static_cast<std::uint32_t>(s.clear_stencil)};
        ++n;
    }

    const VkClearRect r{rect, 0, 1};

    NativeCommandEncoder{frame().main}.clear_attachments(n, attachments.data(), 1, &r);
    count_command(Command::Other);
}

}  // namespace

void clear(VkImageAspectFlags what) {
    require_surface_execution();
    gpu_flush_draws();
    const Target t = target_of(g->state.draw_framebuffer);
    const Clear c = clear_of(t, what);

    // Nothing the masks let through is cleared.
    if (!c.colour && !c.depth && !c.stencil) {
        return;
    }

    const VkImageAspectFlags aspects = (c.colour ? VK_IMAGE_ASPECT_COLOR_BIT : 0u)
                                       | (c.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
                                       | (c.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);

    // Outside a graph pass the clear goes to the graph as immediate work, which calls this again.
    if (!graph_pipeline_active()) {
        GraphImmediateWork::clear_attachments([=] { clear(what); }, aspects);
        return;
    }

    const VkRect2D rect = scissor_rect(t);

    // A scissor with no area clears nothing.
    if (rect.extent.width == 0 || rect.extent.height == 0) {
        return;
    }

    validate_pipeline_clear(t, aspects);
    const bool whole = rect.offset.x == 0 && rect.offset.y == 0
                       && static_cast<int>(rect.extent.width) == t.width
                       && static_cast<int>(rect.extent.height) == t.height;

    // A clear of the whole target with no pass open on it begins the pass cleared.
    if (whole && (!g->rendering || !(g->rendering_target == t))) {
        NativeCommandEncoder::note_image_work();
        begin_rendering(t, c);  // cleared as the drawing begins: no work of its own on a tiler
        return;
    }

    clear_in_pass(t, c, rect);
}

}  // namespace openrac::vk::detail

namespace openrac::vk {

bool test_poison_discards(bool on) {
    // No context: nothing to poison.
    if (detail::g == nullptr) {
        return false;
    }

    detail::g->poison_discards = on;

    return true;
}

void default_framebuffer_depth(bool attached) {
    // With no context there is no default framebuffer to change.
    if (detail::g != nullptr) {
        detail::g->default_depth_detached = !attached;
    }
}

}  // namespace openrac::vk
