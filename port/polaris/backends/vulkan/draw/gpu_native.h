// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Vulkan's names for the interface's (polaris/gpu).

#pragma once

#include <cstddef>
#include <volk.h>

#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/gpu/blend.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/compare.h"
#include "polaris/gpu/texture.h"
#include "polaris/gpu/topology.h"

namespace openrac::renderer::gpu::vulkan {

[[nodiscard]] VkBlendFactor native(Factor factor);
[[nodiscard]] VkBlendOp native(BlendOp op);
[[nodiscard]] VkCompareOp native(Compare compare);
[[nodiscard]] VkPrimitiveTopology native(Topology topology);
[[nodiscard]] VkIndexType native(IndexType type);
[[nodiscard]] VkFormat native(VertexFormat format);
[[nodiscard]] vk::detail::SamplerParams native(const Sampler& sampler);

// Returns the vertex input that reads `field` of `buffer`, whose vertices are `stride` bytes apart.
[[nodiscard]] vk::detail::Attribute native(
    const VertexField& field, unsigned buffer, std::size_t stride
);

}  // namespace openrac::renderer::gpu::vulkan
