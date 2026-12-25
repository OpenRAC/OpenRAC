// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private presentation graph recording on the already chosen main or presentation command buffer.
#pragma once

#include <functional>

#include "common/result.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/graph/command_buffer.h"

namespace openrac::vk::detail {
// An HDR encode that runs before the presentation copy.
struct PresentationEncode {
    Image* staging = nullptr;      // The image the encode writes, or null to write the target.
    std::function<void()> record;  // Records the encode; empty for no encode.
};

// Borrows the source owner through the callback and the acquired screen allocation; its semaphore
// and swapchain lifetime remain context-owned.
// `screen` selects PRESENT exit; offscreen regressions export a transfer-readable stand-in instead.
[[nodiscard]] Result<void> record_presentation(
    VkCommandBuffer command,
    const ImagePtr& source,
    Image& destination,
    bool screen,
    const std::function<void()>& copy,
    const PresentationEncode& encode = {}
);
// Same as record_presentation, but the copy is the graph blit `blit` instead of a callback.
[[nodiscard]] Result<void> record_presentation_blit(
    VkCommandBuffer command,
    const ImagePtr& source,
    Image& destination,
    bool screen,
    const renderer::graph::BlitRegion& blit
);
}  // namespace openrac::vk::detail
