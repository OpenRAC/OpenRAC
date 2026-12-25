// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What OpenGL's numbers are in Vulkan and in the renderer's interface.

#pragma once

#include <optional>
#include <volk.h>

#include "polaris/gpu/format.h"
#include "tests/gl_calls/gl_numbers.h"

namespace openrac::gl {

[[nodiscard]] VkBlendFactor blend_factor(GLenum factor);
[[nodiscard]] VkBlendOp blend_op(GLenum equation);
[[nodiscard]] VkCompareOp compare_op(GLenum function);
[[nodiscard]] VkStencilOp stencil_op(GLenum operation);
[[nodiscard]] VkPrimitiveTopology topology_of(GLenum mode);

// Returns the aspects of the pictures in `mask`, glClear's and glBlitFramebuffer's.
[[nodiscard]] VkImageAspectFlags aspects_of(GLbitfield mask);

// Returns the format of internal format `internal`; none when the renderer has no such format.
[[nodiscard]] std::optional<renderer::gpu::Format> format_of(GLenum internal);

// Returns the format of a vertex input of `size` numbers of `type`, `normalized` or `integer` as
// glVertexAttribPointer is told; VK_FORMAT_UNDEFINED for a type the renderer does not know.
[[nodiscard]] VkFormat vertex_format(GLenum type, int size, bool normalized, bool integer);

// Returns the bytes of one number of `type`.
[[nodiscard]] int type_bytes(GLenum type);

}  // namespace openrac::gl
