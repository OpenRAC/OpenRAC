// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "polaris/backends/vulkan/draw/gpu_native.h"

namespace openrac::renderer::gpu::vulkan {

VkBlendFactor native(Factor factor) {
    // Every factor has one.
    switch (factor) {
        case Factor::Zero:
            return VK_BLEND_FACTOR_ZERO;
        case Factor::One:
            return VK_BLEND_FACTOR_ONE;
        case Factor::SourceColour:
            return VK_BLEND_FACTOR_SRC_COLOR;
        case Factor::SourceAlpha:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case Factor::OneMinusSourceAlpha:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case Factor::TargetColour:
            return VK_BLEND_FACTOR_DST_COLOR;
        case Factor::TargetAlpha:
            return VK_BLEND_FACTOR_DST_ALPHA;
        case Factor::OneMinusTargetAlpha:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case Factor::ConstantColour:
            return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case Factor::ConstantAlpha:
            return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case Factor::OneMinusConstantAlpha:
            return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }

    return VK_BLEND_FACTOR_ONE;
}

VkBlendOp native(BlendOp op) {
    // Every way to put two colours together has one.
    switch (op) {
        case BlendOp::Add:
            return VK_BLEND_OP_ADD;
        case BlendOp::TargetMinusSource:
            return VK_BLEND_OP_REVERSE_SUBTRACT;
        case BlendOp::SourceMinusTarget:
            return VK_BLEND_OP_SUBTRACT;
    }

    return VK_BLEND_OP_ADD;
}

VkCompareOp native(Compare compare) {
    // Every comparison has one.
    switch (compare) {
        case Compare::Always:
            return VK_COMPARE_OP_ALWAYS;
        case Compare::Never:
            return VK_COMPARE_OP_NEVER;
        case Compare::Less:
            return VK_COMPARE_OP_LESS;
        case Compare::Equal:
            return VK_COMPARE_OP_EQUAL;
        case Compare::GreaterEqual:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case Compare::Greater:
            return VK_COMPARE_OP_GREATER;
    }

    return VK_COMPARE_OP_ALWAYS;
}

VkPrimitiveTopology native(Topology topology) {
    // Every topology has one.
    switch (topology) {
        case Topology::Triangles:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case Topology::TriangleStrip:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case Topology::Lines:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    }

    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

VkIndexType native(IndexType type) {
    return type == IndexType::Bits32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
}

VkFormat native(VertexFormat format) {
    // Every format has one.
    switch (format) {
        case VertexFormat::Float1:
            return VK_FORMAT_R32_SFLOAT;
        case VertexFormat::Float2:
            return VK_FORMAT_R32G32_SFLOAT;
        case VertexFormat::Float3:
            return VK_FORMAT_R32G32B32_SFLOAT;
        case VertexFormat::Float4:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case VertexFormat::Half4:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case VertexFormat::UnitByte1:
            return VK_FORMAT_R8_UNORM;
        case VertexFormat::UnitByte4:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case VertexFormat::Byte4:
            return VK_FORMAT_R8G8B8A8_UINT;
        case VertexFormat::Whole3:
            return VK_FORMAT_R32G32B32_UINT;
    }

    return VK_FORMAT_UNDEFINED;
}

vk::detail::SamplerParams native(const Sampler& sampler) {
    const auto filter = [](bool nearest) {
        return nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    };
    const auto wrap = [](Wrap past) {
        return past == Wrap::Repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT
                                    : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    };
    const Filter reduced = sampler.reduced;

    return {
        .min = filter(reduced == Filter::Nearest || reduced == Filter::NearestCopy),
        .mag = filter(sampler.enlarged == Filter::Nearest),
        .mipmapped = reduced == Filter::Smooth || reduced == Filter::NearestCopy,
        .mip = reduced == Filter::Smooth ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                         : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .across = wrap(sampler.across),
        .down = wrap(sampler.down),
    };
}

vk::detail::Attribute native(const VertexField& field, unsigned buffer, std::size_t stride) {
    return {
        .enabled = true,
        .format = native(field.format),
        .stride = static_cast<unsigned>(stride),
        .offset = field.offset,
        .buffer = buffer,
    };
}

}  // namespace openrac::renderer::gpu::vulkan
