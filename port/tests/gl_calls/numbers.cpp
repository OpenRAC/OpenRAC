// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "tests/gl_calls/numbers.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace openrac::gl {

namespace {

// The vertex input formats of one GL component type, by component count: read as raw integers,
// as normalised values and as scaled values. A float type reads the same in each way.
struct VertexFormats {
    GLenum type;                         // The GL component type.
    std::array<VkFormat, 4> integer;     // Read as raw integers.
    std::array<VkFormat, 4> normalized;  // Read as normalised values.
    std::array<VkFormat, 4> scaled;      // Read as scaled values.
};

// The formats of each GL component type the backend reads.
constexpr std::array<VertexFormats, 8> kVertexFormats = {
    VertexFormats{
        GL_FLOAT,
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
    },
    VertexFormats{
        GL_HALF_FLOAT,
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
    },
    VertexFormats{
        GL_UNSIGNED_BYTE,
        {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT},
        {VK_FORMAT_R8_UNORM,
         VK_FORMAT_R8G8_UNORM,
         VK_FORMAT_R8G8B8_UNORM,
         VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R8_USCALED,
         VK_FORMAT_R8G8_USCALED,
         VK_FORMAT_R8G8B8_USCALED,
         VK_FORMAT_R8G8B8A8_USCALED},
    },
    VertexFormats{
        kGlByte,
        {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT},
        {VK_FORMAT_R8_SNORM,
         VK_FORMAT_R8G8_SNORM,
         VK_FORMAT_R8G8B8_SNORM,
         VK_FORMAT_R8G8B8A8_SNORM},
        {VK_FORMAT_R8_SSCALED,
         VK_FORMAT_R8G8_SSCALED,
         VK_FORMAT_R8G8B8_SSCALED,
         VK_FORMAT_R8G8B8A8_SSCALED},
    },
    VertexFormats{
        GL_UNSIGNED_SHORT,
        {VK_FORMAT_R16_UINT,
         VK_FORMAT_R16G16_UINT,
         VK_FORMAT_R16G16B16_UINT,
         VK_FORMAT_R16G16B16A16_UINT},
        {VK_FORMAT_R16_UNORM,
         VK_FORMAT_R16G16_UNORM,
         VK_FORMAT_R16G16B16_UNORM,
         VK_FORMAT_R16G16B16A16_UNORM},
        {VK_FORMAT_R16_USCALED,
         VK_FORMAT_R16G16_USCALED,
         VK_FORMAT_R16G16B16_USCALED,
         VK_FORMAT_R16G16B16A16_USCALED},
    },
    VertexFormats{
        GL_SHORT,
        {VK_FORMAT_R16_SINT,
         VK_FORMAT_R16G16_SINT,
         VK_FORMAT_R16G16B16_SINT,
         VK_FORMAT_R16G16B16A16_SINT},
        {VK_FORMAT_R16_SNORM,
         VK_FORMAT_R16G16_SNORM,
         VK_FORMAT_R16G16B16_SNORM,
         VK_FORMAT_R16G16B16A16_SNORM},
        {VK_FORMAT_R16_SSCALED,
         VK_FORMAT_R16G16_SSCALED,
         VK_FORMAT_R16G16B16_SSCALED,
         VK_FORMAT_R16G16B16A16_SSCALED},
    },
    VertexFormats{
        GL_UNSIGNED_INT,
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
    },
    VertexFormats{
        GL_INT,
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
    },
};

}  // namespace

VkBlendFactor blend_factor(GLenum f) {
    // GL blend factors map one to one onto Vulkan's.
    switch (f) {
        case GL_ZERO:
            return VK_BLEND_FACTOR_ZERO;
        case GL_ONE:
            return VK_BLEND_FACTOR_ONE;
        case GL_SRC_COLOR:
            return VK_BLEND_FACTOR_SRC_COLOR;
        case GL_ONE_MINUS_SRC_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case GL_SRC_ALPHA:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case GL_ONE_MINUS_SRC_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case GL_DST_ALPHA:
            return VK_BLEND_FACTOR_DST_ALPHA;
        case GL_ONE_MINUS_DST_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case GL_DST_COLOR:
            return VK_BLEND_FACTOR_DST_COLOR;
        case GL_ONE_MINUS_DST_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case GL_CONSTANT_COLOR:
            return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case GL_ONE_MINUS_CONSTANT_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case GL_CONSTANT_ALPHA:
            return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case GL_ONE_MINUS_CONSTANT_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        case 0x0308:
            return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default:
            return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp blend_op(GLenum e) {
    // GL blend equations map one to one onto Vulkan's blend ops.
    switch (e) {
        case GL_FUNC_SUBTRACT:
            return VK_BLEND_OP_SUBTRACT;
        case GL_FUNC_REVERSE_SUBTRACT:
            return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 0x8007:
            return VK_BLEND_OP_MIN;
        case 0x8008:
            return VK_BLEND_OP_MAX;
        default:
            return VK_BLEND_OP_ADD;
    }
}

VkCompareOp compare_op(GLenum f) {
    // GL depth and stencil functions map one to one onto Vulkan's compare ops.
    switch (f) {
        case GL_NEVER:
            return VK_COMPARE_OP_NEVER;
        case GL_LESS:
            return VK_COMPARE_OP_LESS;
        case GL_EQUAL:
            return VK_COMPARE_OP_EQUAL;
        case GL_LEQUAL:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case GL_GREATER:
            return VK_COMPARE_OP_GREATER;
        case GL_NOTEQUAL:
            return VK_COMPARE_OP_NOT_EQUAL;
        case GL_GEQUAL:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default:
            return VK_COMPARE_OP_ALWAYS;
    }
}

VkStencilOp stencil_op(GLenum op) {
    // GL stencil actions map one to one onto Vulkan's stencil ops.
    switch (op) {
        case GL_ZERO:
            return VK_STENCIL_OP_ZERO;
        case GL_REPLACE:
            return VK_STENCIL_OP_REPLACE;
        case 0x1E02:
            return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 0x1E03:
            return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 0x150A:
            return VK_STENCIL_OP_INVERT;
        case GL_INCR_WRAP:
            return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case GL_DECR_WRAP:
            return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default:
            return VK_STENCIL_OP_KEEP;
    }
}

VkPrimitiveTopology topology_of(GLenum mode) {
    // GL draw modes map onto Vulkan topologies.
    switch (mode) {
        case GL_POINTS:
            return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case GL_LINES:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case GL_LINE_STRIP:
            return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case GL_TRIANGLE_STRIP:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case GL_TRIANGLE_FAN:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        default:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkImageAspectFlags aspects_of(GLbitfield mask) {
    return ((mask & GL_COLOR_BUFFER_BIT) != 0 ? VK_IMAGE_ASPECT_COLOR_BIT : 0u)
           | ((mask & GL_DEPTH_BUFFER_BIT) != 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u)
           | ((mask & GL_STENCIL_BUFFER_BIT) != 0 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
}

std::optional<renderer::gpu::Format> format_of(GLenum internal) {
    using enum renderer::gpu::Format;

    // Sized formats, and the names GL has for "some format with these channels".
    switch (internal) {
        case GL_RGBA8:
        case GL_RGBA:
        case GL_RGB:
            return Rgba8;
        case kGlR8:
        case kGlRed:
            return R8;
        case GL_R32UI:
            return R32Whole;
        case GL_RGBA32UI:
            return Rgba32Whole;
        case GL_RGBA32F:
            return Rgba32Float;
        case GL_RGBA16F:
            return Rgba16Float;
        case GL_R11F_G11F_B10F:
            return Rgb11Float;
        case GL_RG16:
            return Rg16;
        case GL_RG32F:
            return Rg32Float;
        case kGlR32f:
            return R32Float;
        case kGlRg16f:
            return Rg16Float;
        case GL_DEPTH_COMPONENT:
        case GL_DEPTH_COMPONENT24:
            return Depth24;
        case GL_DEPTH_COMPONENT32F:
            return Depth32Float;
        case GL_DEPTH_STENCIL:
        case GL_DEPTH24_STENCIL8:
            return Depth24Stencil8;
        case GL_DEPTH32F_STENCIL8:
            return Depth32FloatStencil8;
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
            return Bc1;
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
            return Bc2;
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
            return Bc3;
        case GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT:
            return Bc6Float;
        case GL_COMPRESSED_RGBA_BPTC_UNORM:
            return Bc7;
        case GL_COMPRESSED_RGBA_ASTC_4x4_KHR:
            return Astc4;
        case GL_COMPRESSED_RGBA_ASTC_8x8_KHR:
            return Astc8;
        default:
            return std::nullopt;
    }
}

VkFormat vertex_format(GLenum type, int size, bool normalized, bool integer) {
    const auto at = static_cast<std::size_t>(std::clamp(size, 1, 4) - 1);
    const auto row = std::ranges::find(kVertexFormats, type, &VertexFormats::type);

    // A type the backend does not read has no format.
    if (row == kVertexFormats.end()) {
        return VK_FORMAT_UNDEFINED;
    }

    // Integer inputs read raw integers; others read normalised or scaled values.
    if (integer) {
        return row->integer[at];
    }

    return normalized ? row->normalized[at] : row->scaled[at];
}

int type_bytes(GLenum type) {
    // Bytes of one component of each GL vertex type.
    switch (type) {
        case GL_UNSIGNED_BYTE:
        case kGlByte:
            return 1;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:
        case GL_HALF_FLOAT:
            return 2;
        default:
            return 4;
    }
}

}  // namespace openrac::gl
