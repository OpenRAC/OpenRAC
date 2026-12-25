// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The render passes that stand in for dynamic rendering (render_passes.h). The barriers are the
// caller's, as with dynamic rendering: every attachment enters and leaves a pass in one layout.

#include "polaris/backends/vulkan/commands/render_passes.h"

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk {
namespace {

using detail::check;
using detail::g;

constexpr VkImageLayout kColourLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout kDepthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

// What is done to an aspect as a pass begins and ends; kept by default.
struct Operations {
    VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_LOAD;
    VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_STORE;

    auto operator<=>(const Operations&) const = default;
};

// All a render pass is made from.
struct PassKey {
    VkFormat colour_format = VK_FORMAT_UNDEFINED;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    Operations colour, depth, stencil;
    bool resolves_colour = false;
    VkImageAspectFlags resolved_depth = 0;  // The aspects of the depth image that are resolved.

    auto operator<=>(const PassKey&) const = default;
};

// The most attachments a pass has: colour, its resolve, depth and its resolve, in this order.
constexpr std::size_t kMostAttachments = 4;

struct FramebufferKey {
    VkRenderPass pass = VK_NULL_HANDLE;
    std::array<VkImageView, kMostAttachments> views{};

    auto operator<=>(const FramebufferKey&) const = default;
};

std::mutex g_passes_mutex;  // Guards g_passes: the pre-warm workers make pipelines too.
std::map<PassKey, VkRenderPass> g_passes;
std::map<FramebufferKey, VkFramebuffer> g_framebuffers;
std::map<VkImageView, AttachmentShape> g_attachments;

// The attachments of a pass as they are collected, each at the next index.
struct Attachments {
    std::array<VkAttachmentDescription, kMostAttachments> descriptions{};
    std::uint32_t count = 0;

    // Adds an attachment that stays in `layout` and returns the reference to it.
    VkAttachmentReference add(
        VkFormat format,
        VkSampleCountFlagBits samples,
        const Operations& main,
        const Operations& stencil,
        VkImageLayout layout
    ) {
        descriptions[count] = {
            0, format, samples, main.load, main.store, stencil.load, stencil.store, layout, layout
        };

        return {count++, layout};
    }
};

VkAttachmentReference2 reference2(const VkAttachmentReference& from, VkImageAspectFlags aspects) {
    return {
        VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, from.attachment, from.layout, aspects
    };
}

// Makes a pass that resolves the aspects `resolved` of the attachment `depth` into `target`: only
// vkCreateRenderPass2 can say so.
VkResult make_depth_resolve_pass(
    const Attachments& attachments,
    const VkAttachmentReference& depth,
    const VkAttachmentReference& target,
    VkImageAspectFlags resolved,
    VkRenderPass* made
) {
    std::array<VkAttachmentDescription2, kMostAttachments> descriptions{};

    // The same descriptions in the newer structure.
    for (std::uint32_t i = 0; i < attachments.count; ++i) {
        const VkAttachmentDescription& from = attachments.descriptions[i];

        descriptions[i] =
            {VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
             nullptr,
             from.flags,
             from.format,
             from.samples,
             from.loadOp,
             from.storeOp,
             from.stencilLoadOp,
             from.stencilStoreOp,
             from.initialLayout,
             from.finalLayout};
    }

    const auto mode = [resolved](VkImageAspectFlags aspect) {
        return (resolved & aspect) != 0 ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
    };
    const VkAttachmentReference2 depth2 = reference2(depth, resolved);
    const VkAttachmentReference2 target2 = reference2(target, resolved);

    VkSubpassDescriptionDepthStencilResolve resolve{
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE
    };
    resolve.depthResolveMode = mode(VK_IMAGE_ASPECT_DEPTH_BIT);
    resolve.stencilResolveMode = mode(VK_IMAGE_ASPECT_STENCIL_BIT);
    resolve.pDepthStencilResolveAttachment = &target2;
    VkSubpassDescription2 subpass{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};

    subpass.pNext = &resolve;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &depth2;
    VkRenderPassCreateInfo2 info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};

    info.attachmentCount = attachments.count;
    info.pAttachments = descriptions.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpass;

    return vkCreateRenderPass2(g->device, &info, nullptr, made);
}

VkResult make_pass(const PassKey& key, VkRenderPass* made) {
    constexpr Operations kKept;
    constexpr Operations kUnread{VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE};
    Attachments attachments;
    VkAttachmentReference colour{}, colour_target{}, depth{};
    VkSubpassDescription subpass{};

    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;

    // The colour attachment.
    if (key.colour_format != VK_FORMAT_UNDEFINED) {
        colour = attachments.add(key.colour_format, key.samples, key.colour, kKept, kColourLayout);
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colour;
    }

    // The image its samples are averaged into.
    if (key.resolves_colour) {
        colour_target = attachments.add(
            key.colour_format, VK_SAMPLE_COUNT_1_BIT, kUnread, kKept, kColourLayout
        );
        subpass.pResolveAttachments = &colour_target;
    }

    // The depth and stencil image.
    if (key.depth_format != VK_FORMAT_UNDEFINED) {
        depth =
            attachments.add(key.depth_format, key.samples, key.depth, key.stencil, kDepthLayout);
        subpass.pDepthStencilAttachment = &depth;
    }

    // An aspect of the target that is not resolved keeps what it holds.
    if (key.resolved_depth != 0) {
        const VkAttachmentReference target =
            attachments.add(key.depth_format, VK_SAMPLE_COUNT_1_BIT, kKept, kKept, kDepthLayout);

        return make_depth_resolve_pass(attachments, depth, target, key.resolved_depth, made);
    }

    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};

    info.attachmentCount = attachments.count;
    info.pAttachments = attachments.descriptions.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpass;

    return vkCreateRenderPass(g->device, &info, nullptr, made);
}

// The render pass of `key`, made on its first use; null when the driver refuses it.
VkRenderPass pass_for(const PassKey& key) {
    const std::scoped_lock lock(g_passes_mutex);

    const auto [at, added] = g_passes.try_emplace(key, VkRenderPass{VK_NULL_HANDLE});

    // A new key, or one refused before.
    if (at->second == VK_NULL_HANDLE && !check(make_pass(key, &at->second), "a render pass")) {
        at->second = VK_NULL_HANDLE;
    }

    return at->second;
}

// The framebuffer of `key`'s views, `count` of them, made on its first use; null when the driver
// refuses it.
VkFramebuffer framebuffer_for(const FramebufferKey& key, std::uint32_t count, VkExtent2D extent) {
    const auto [at, added] = g_framebuffers.try_emplace(key, VkFramebuffer{VK_NULL_HANDLE});

    // Made before.
    if (at->second != VK_NULL_HANDLE) {
        return at->second;
    }

    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};

    info.renderPass = key.pass;
    info.attachmentCount = count;
    info.pAttachments = key.views.data();
    info.width = extent.width;
    info.height = extent.height;
    info.layers = 1;

    // The driver may refuse it.
    if (!check(vkCreateFramebuffer(g->device, &info, nullptr, &at->second), "a framebuffer")) {
        at->second = VK_NULL_HANDLE;
    }

    return at->second;
}

// The operations of the attachment at `from`; an aspect that is no attachment is kept.
Operations operations_of(const VkRenderingAttachmentInfo* from) {
    return from != nullptr ? Operations{from->loadOp, from->storeOp} : Operations{};
}

// Collects the views and clear values of a pass and the key it is made from.
struct PassBegin {
    PassKey key;
    FramebufferKey framebuffer;
    std::array<VkClearValue, kMostAttachments> clears{};
    std::uint32_t count = 0;
    VkExtent2D extent{~0u, ~0u};  // The smallest of the attachments'.

    // Adds `view` and returns what was noted of it.
    AttachmentShape add(VkImageView view, const VkClearValue& clear) {
        const AttachmentShape shape = g_attachments.at(view);

        framebuffer.views[count] = view;
        clears[count++] = clear;
        extent.width = std::min(extent.width, shape.extent.width);
        extent.height = std::min(extent.height, shape.extent.height);

        return shape;
    }

    void add_colour(const VkRenderingAttachmentInfo& colour) {
        const AttachmentShape shape = add(colour.imageView, colour.clearValue);

        key.colour_format = shape.format;
        key.samples = shape.samples;
        key.colour = operations_of(&colour);

        // Its samples are averaged into another image.
        if (colour.resolveMode != VK_RESOLVE_MODE_NONE) {
            key.resolves_colour = true;
            add(colour.resolveImageView, {});
        }
    }

    // Adds the image of `depth`, `stencil` or both; one of them is not null.
    void add_depth(
        const VkRenderingAttachmentInfo* depth, const VkRenderingAttachmentInfo* stencil
    ) {
        const VkRenderingAttachmentInfo& any = depth != nullptr ? *depth : *stencil;
        VkClearValue clear = any.clearValue;

        // Each aspect clears to its own value.
        if (stencil != nullptr) {
            clear.depthStencil.stencil = stencil->clearValue.depthStencil.stencil;
        }

        const AttachmentShape shape = add(any.imageView, clear);

        key.depth_format = shape.format;
        key.samples = shape.samples;
        key.depth = operations_of(depth);
        key.stencil = operations_of(stencil);

        // One sample is kept in another image: of the aspects that are attachments, or of all the
        // format has where the device resolves only both.
        if (any.resolveMode != VK_RESOLVE_MODE_NONE) {
            const bool both = !g->resolves_one_aspect && detail::has_stencil(shape.format);

            key.resolved_depth = (depth != nullptr || both ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
                                 | (stencil != nullptr || both ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
            add(any.resolveImageView, {});
        }
    }
};

}  // namespace

VKAPI_ATTR void VKAPI_CALL
begin_render_pass(VkCommandBuffer command, const VkRenderingInfo* rendering) {
    PassBegin begin;

    // The colour attachment and its resolve.
    if (rendering->colorAttachmentCount != 0) {
        begin.add_colour(rendering->pColorAttachments[0]);
    }

    // The depth and stencil image and its resolve.
    if (rendering->pDepthAttachment != nullptr || rendering->pStencilAttachment != nullptr) {
        begin.add_depth(rendering->pDepthAttachment, rendering->pStencilAttachment);
    }

    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};

    info.renderPass = begin.framebuffer.pass = pass_for(begin.key);
    info.framebuffer = framebuffer_for(begin.framebuffer, begin.count, begin.extent);
    info.renderArea = rendering->renderArea;
    info.clearValueCount = begin.count;
    info.pClearValues = begin.clears.data();
    const bool secondary =
        (rendering->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT) != 0;

    vkCmdBeginRenderPass(
        command,
        &info,
        secondary ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS : VK_SUBPASS_CONTENTS_INLINE
    );
}

VKAPI_ATTR void VKAPI_CALL end_render_pass(VkCommandBuffer command) {
    vkCmdEndRenderPass(command);
}

VkRenderPass compatible_render_pass(
    VkFormat colour, VkFormat depth, VkSampleCountFlagBits samples
) {
    // Operations and resolves do not matter to compatibility.
    PassKey key;

    key.colour_format = colour;
    key.depth_format = depth;
    key.samples = samples;

    return pass_for(key);
}

void note_attachment(VkImageView view, const AttachmentShape& shape) {
    g_attachments[view] = shape;
}

void forget_attachment(VkImageView view) {
    // Only an attachment has framebuffers.
    if (g_attachments.erase(view) == 0) {
        return;
    }

    std::erase_if(g_framebuffers, [view](const auto& entry) {
        const auto& views = entry.first.views;

        // Made with other views.
        if (std::find(views.begin(), views.end(), view) == views.end()) {
            return false;
        }

        vkDestroyFramebuffer(g->device, entry.second, nullptr);

        return true;
    });
}

void destroy_render_passes() {
    // The framebuffers first: they name their pass.
    for (const auto& [key, framebuffer] : std::exchange(g_framebuffers, {})) {
        vkDestroyFramebuffer(g->device, framebuffer, nullptr);
    }

    g_attachments.clear();
    const std::scoped_lock lock(g_passes_mutex);

    // Every pass made.
    for (const auto& [key, pass] : std::exchange(g_passes, {})) {
        vkDestroyRenderPass(g->device, pass, nullptr);
    }
}

}  // namespace openrac::vk
