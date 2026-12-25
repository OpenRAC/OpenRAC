// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tests' OpenGL calls (gl_calls.h): the state of draws, queries and glFinish.

#include "tests/gl_calls/state.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <volk.h>

#include "polaris/backends/vulkan/pipelines/programs.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/gl_calls/numbers.h"

namespace openrac::gl {

using namespace vk::detail;

namespace {

void enable_cap(GLenum cap, bool on) {
    State& s = g->state;

    // The capabilities the renderer keeps state for.
    switch (cap) {
        case GL_BLEND:
            set_draw_state(s.blend, on);
            break;
        case GL_DEPTH_TEST:
            set_draw_state(s.depth_test, on);
            break;
        case GL_CULL_FACE:
            set_draw_state(s.cull, on);
            break;
        case GL_SCISSOR_TEST:
            set_draw_state(s.scissor_test, on);
            break;
        case GL_STENCIL_TEST:
            set_draw_state(s.stencil_test, on);
            break;
        case GL_DEPTH_CLAMP:
            set_draw_state(s.depth_clamp, on);
            break;
        // Clip distances are always on in Vulkan for a shader that writes them; multisampling is
        // the target's.
        default:
            break;
    }
}

}  // namespace

void glBlendEquation(GLenum mode) {
    set_draw_state(g->state.blend_equation, blend_op(mode));
}

void glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    State& s = g->state;

    set_draw_state(s.blend_src_rgb, blend_factor(sr));
    set_draw_state(s.blend_dst_rgb, blend_factor(dr));
    set_draw_state(s.blend_src_a, blend_factor(sa));
    set_draw_state(s.blend_dst_a, blend_factor(da));
}

void glColorMask(GLboolean r, GLboolean gr, GLboolean b, GLboolean a) {
    set_draw_state(g->state.colour_mask[0], r != GL_FALSE);
    set_draw_state(g->state.colour_mask[1], gr != GL_FALSE);
    set_draw_state(g->state.colour_mask[2], b != GL_FALSE);
    set_draw_state(g->state.colour_mask[3], a != GL_FALSE);
}

void glCullFace(GLenum mode) {
    set_draw_state(
        g->state.cull_face,
        mode == GL_FRONT            ? VK_CULL_MODE_FRONT_BIT
        : mode == GL_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK
                                    : VK_CULL_MODE_BACK_BIT
    );
}

void glDepthFunc(GLenum f) {
    set_draw_state(g->state.depth_func, compare_op(f));
}

void glDepthMask(GLboolean flag) {
    set_draw_state(g->state.depth_mask, flag != GL_FALSE);
}

void glDisable(GLenum cap) {
    enable_cap(cap, false);
}

void glEnable(GLenum cap) {
    enable_cap(cap, true);
}

void glFinish() {
    ++draw_state_changes.state;

    flush_and_wait();
}

void glFrontFace(GLenum mode) {
    // The same rows seen from the other side: what GL calls counter-clockwise, Vulkan's sign of the
    // area calls clockwise.
    set_draw_state(
        g->state.front_face,
        mode == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE
    );
}

GLenum glGetError() {
    // GL's number for each reason the backend has.
    switch (std::exchange(g->refused, Refusal::None)) {
        case Refusal::None:
            return GL_NO_ERROR;
        case Refusal::Format:
            return kGlInvalidEnum;
        case Refusal::Size:
            return kGlInvalidValue;
        case Refusal::Work:
            return kGlInvalidOperation;
    }

    return GL_NO_ERROR;
}

void glGetIntegerv(GLenum name, GLint* data) {
    const VkPhysicalDeviceLimits& l = g->properties.limits;

    // The limits and state the game queries; names it does not use read 0.
    switch (name) {
        case GL_MAX_TEXTURE_SIZE:
            *data = static_cast<GLint>(l.maxImageDimension2D);
            return;
        case GL_SAMPLES:
            *data = static_cast<GLint>(target_of(g->state.draw_framebuffer).samples);
            return;
        case GL_MAX_SAMPLES:
            *data = max_samples(l);
            return;
        case GL_MAJOR_VERSION:
            *data = 4;
            return;
        case GL_MINOR_VERSION:
            *data = 1;
            return;
        case 0x90DD:
            *data = kUniformBindings;
            return;  // GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS
        case kGlUniformBufferOffsetAlignment:
            *data = static_cast<GLint>(l.minUniformBufferOffsetAlignment);
            return;
        case kGlMaxCombinedTextureUnits:
            *data = kUnits;
            return;
        case kGlMaxTextureBufferSize:
            *data =
                static_cast<GLint>(std::min<std::uint32_t>(l.maxTexelBufferElements, 0x7FFFFFFF));
            return;
        case kGlMaxVertexAttribs:
            *data = kAttributes;
            return;
        case kGlMaxUniformBlockSize:
            *data =
                static_cast<GLint>(std::min<std::uint32_t>(l.maxUniformBufferRange, 0x7FFFFFFF));
            return;
        case kGlFramebufferBinding:
            *data = static_cast<GLint>(g->state.draw_framebuffer);
            return;
        case kGlTextureBindingSlot:
            *data = static_cast<GLint>(g->state.unit_2d[bindings().active_unit]);
            return;
        case kGlViewportQuery:
            std::memcpy(data, g->state.viewport, sizeof g->state.viewport);
            return;
        default:
            *data = 0;
            return;
    }
}

void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    set_draw_state(g->state.scissor[0], x);
    set_draw_state(g->state.scissor[1], y);
    set_draw_state(g->state.scissor[2], w);
    set_draw_state(g->state.scissor[3], h);
}

void glStencilFunc(GLenum func, GLint ref, GLuint mask) {
    set_draw_state(g->state.stencil_func, compare_op(func));
    set_draw_state(g->state.stencil_ref, ref);
    set_draw_state(g->state.stencil_value_mask, mask);
}

void glStencilMask(GLuint mask) {
    set_draw_state(g->state.stencil_write_mask, mask);
}

void glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass) {
    const StencilFace f{stencil_op(sfail), stencil_op(dpfail), stencil_op(dppass)};

    // GL_FRONT_AND_BACK sets both faces.
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
        set_draw_state(g->state.stencil_front, f);
    }

    // GL_FRONT_AND_BACK sets both faces.
    if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
        set_draw_state(g->state.stencil_back, f);
    }
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    set_draw_state(g->state.viewport[0], x);
    set_draw_state(g->state.viewport[1], y);
    set_draw_state(g->state.viewport[2], w);
    set_draw_state(g->state.viewport[3], h);
}

}  // namespace openrac::gl
