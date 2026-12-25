// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Immutable per-frame compute bindings, prepared before graph compilation and never reused across
// frame slots.
#pragma once
#include <array>

#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/graph/command_buffer.h"

namespace openrac::vk::detail {
// Descriptors and offsets borrow frame storage; graph bindings pin sampled image allocations.
struct PreparedDispatch {
    // Program-owned pipeline, stable through scoped execution.
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;      // Matching immutable program layout.
    VkDescriptorSet descriptors = VK_NULL_HANDLE;  // Frame-pool descriptor allocation.
    std::uint32_t uniform_offset = 0;     // Frozen offset of the frame's loose uniform upload.
    bool dynamic_uniforms = false;        // Whether the layout takes the frozen dynamic offset.
    renderer::graph::Dispatch command{};  // The group counts.
};

// Records only the frozen bindings and dispatch; graph entry barriers already establish visibility.
void record_prepared_dispatch(const PreparedDispatch& packet);
}  // namespace openrac::vk::detail
