// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Dynamic rendering for a device without it (Vulkan 1.1 and 1.2 drivers that lack
// VK_KHR_dynamic_rendering, on older phones). The backend draws with vkCmdBeginRendering
// everywhere; here the same call begins a render pass object made for its attachments, kept and
// used again. The graphics thread calls all of it but compatible_render_pass, which any thread may
// call.

#pragma once

#include <volk.h>

namespace openrac::vk {

// vkCmdBeginRendering and vkCmdEndRendering with a render pass and a framebuffer. The device's
// setup points the Vulkan names at these, so no caller sees a difference. At most one colour
// attachment and one depth-stencil image, as the backend draws.
VKAPI_ATTR void VKAPI_CALL
begin_render_pass(VkCommandBuffer command, const VkRenderingInfo* rendering);
VKAPI_ATTR void VKAPI_CALL end_render_pass(VkCommandBuffer command);

// A render pass a pipeline or a secondary buffer for these formats and samples may be made with;
// VK_FORMAT_UNDEFINED for no attachment, null when the driver refuses it.
[[nodiscard]] VkRenderPass compatible_render_pass(
    VkFormat colour, VkFormat depth, VkSampleCountFlagBits samples
);

// What the calls above need to know of an attachment's view: noted when the view is made.
struct AttachmentShape {
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkExtent2D extent{};
};

void note_attachment(VkImageView view, const AttachmentShape& shape);
// Drops `view` and the framebuffers made with it, before the view is destroyed.
void forget_attachment(VkImageView view);
// Destroys every render pass and framebuffer, with the GPU idle.
void destroy_render_passes();

}  // namespace openrac::vk
