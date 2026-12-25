// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tests' OpenGL calls (gl_calls.h): framebuffers, renderbuffers, clears and copies.

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <volk.h>

#include "polaris/backends/vulkan/vk_internal.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/gl_calls/numbers.h"
#include "tests/gl_calls/state.h"

namespace openrac::gl {

using namespace vk::detail;

namespace {

Framebuffer* bound_framebuffer(GLenum target) {
    return g->framebuffers.find(
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer
    );
}

constexpr GLenum kGlColour = 0x1800;  // GL_COLOR

constexpr GLenum kGlDepth = 0x1801;  // GL_DEPTH

constexpr GLenum kGlStencil = 0x1802;  // GL_STENCIL

}  // namespace

void glBindFramebuffer(GLenum target, GLuint name) {
    check_live(g->framebuffers, name, "framebuffer");

    // GL_FRAMEBUFFER binds both the draw and the read framebuffer.
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        set_draw_state(g->state.draw_framebuffer, name);
    }

    // GL_FRAMEBUFFER binds both the draw and the read framebuffer.
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) {
        g->state.read_framebuffer = name;
    }
}

void glBindRenderbuffer(GLenum, GLuint name) {
    ++draw_state_changes.state;

    bindings().renderbuffer = name;
}

// NOLINTNEXTLINE(readability-function-size): glBlitFramebuffer, GL's own parameter list
void glBlitFramebuffer(
    GLint sx0,
    GLint sy0,
    GLint sx1,
    GLint sy1,
    GLint dx0,
    GLint dy0,
    GLint dx1,
    GLint dy1,
    GLbitfield mask,
    GLenum filter
) {
    ++draw_state_changes.state;

    const std::array<GLint, 8> rects = {sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1};

    copy_pictures(
        g->state.read_framebuffer,
        g->state.draw_framebuffer,
        rects,
        aspects_of(mask),
        filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST
    );
}

GLenum glCheckFramebufferStatus(GLenum target) {
    ++draw_state_changes.state;

    constexpr GLenum kIncompleteAttachment = 0x8CD6;

    const GLuint name =
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer;
    const Framebuffer* framebuffer = g->framebuffers.find(name);

    return complete(framebuffer ? *framebuffer : Framebuffer{}, target_of(name))
               ? GL_FRAMEBUFFER_COMPLETE
               : kIncompleteAttachment;
}

void glClear(GLbitfield mask) {
    ++draw_state_changes.state;

    clear(aspects_of(mask));
}

void glClearColor(GLfloat r, GLfloat gr, GLfloat b, GLfloat a) {
    g->state.clear_colour[0] = r;
    g->state.clear_colour[1] = gr;
    g->state.clear_colour[2] = b;
    g->state.clear_colour[3] = a;
}

void glClearDepth(GLdouble d) {
    g->state.clear_depth = static_cast<float>(std::clamp(d, 0.0, 1.0));
}

void glClearStencil(GLint s) {
    g->state.clear_stencil = s;
}

void glDeleteFramebuffers(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named framebuffer.
    for (GLsizei i = 0; i < n; ++i) {
        drop_framebuffer(names[i]);
    }
}

void glDeleteRenderbuffers(GLsizei n, const GLuint* names) {
    ++draw_state_changes.state;

    // Delete each named renderbuffer; a name that is no renderbuffer is skipped.
    for (GLsizei i = 0; i < n; ++i) {
        auto it = g->renderbuffers.objects.find(names[i]);

        // The name is a renderbuffer: its image is freed once the GPU is done with it.
        if (it != g->renderbuffers.objects.end()) {
            retire(std::move(it->second.image));
            g->renderbuffers.erase(names[i]);
        }
    }
}

void glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum, GLuint renderbuffer) {
    ++draw_state_changes.state;

    Framebuffer* fb = bound_framebuffer(target);

    // The default framebuffer's attachments cannot be changed.
    if (fb == nullptr) {
        return;
    }

    // A renderbuffer replaces any texture on the same attachment; depth and depth-stencil share
    // one.
    if (attachment == GL_COLOR_ATTACHMENT0) {
        fb->colour_renderbuffer = renderbuffer;
        fb->colour_texture = 0;
    } else if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        fb->depth_renderbuffer = renderbuffer;
        fb->depth_texture = 0;
    }
}

void glFramebufferTexture2D(GLenum target, GLenum attachment, GLenum, GLuint texture, GLint) {
    ++draw_state_changes.state;

    Framebuffer* fb = bound_framebuffer(target);

    // The default framebuffer's attachments cannot be changed.
    if (fb == nullptr) {
        return;
    }

    // A texture replaces any renderbuffer on the same attachment; depth and depth-stencil share
    // one.
    if (attachment == GL_COLOR_ATTACHMENT0) {
        fb->colour_texture = texture;
        fb->colour_renderbuffer = 0;
    } else if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
        fb->depth_texture = texture;
        fb->depth_renderbuffer = 0;
    }
}

void glGenFramebuffers(GLsizei n, GLuint* names) {
    // Each name is a new framebuffer object.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->framebuffers.add();
    }
}

void glGenRenderbuffers(GLsizei n, GLuint* names) {
    ++draw_state_changes.state;

    // Each name is a new renderbuffer.
    for (GLsizei i = 0; i < n; ++i) {
        names[i] = g->renderbuffers.add();
    }
}

void glInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum* attachments) {
    ++draw_state_changes.state;

    // No list, nothing to invalidate.
    if (attachments == nullptr) {
        return;
    }

    const GLuint name =
        target == GL_READ_FRAMEBUFFER ? g->state.read_framebuffer : g->state.draw_framebuffer;
    bool colour = false;
    VkImageAspectFlags depth = 0;

    // Each buffer named, in the default framebuffer's names or a framebuffer object's.
    for (GLsizei n = 0; n < count; ++n) {
        const GLenum attachment = attachments[n];

        // Colour 0 is the only colour attachment the backend draws into.
        if (attachment == (name == 0 ? kGlColour : GL_COLOR_ATTACHMENT0)) {
            colour = true;
        }

        // Depth, stencil, or both at once (a framebuffer object's name for the pair).
        if (attachment == (name == 0 ? kGlDepth : GL_DEPTH_ATTACHMENT)
            || (name != 0 && attachment == GL_DEPTH_STENCIL_ATTACHMENT)) {
            depth |= VK_IMAGE_ASPECT_DEPTH_BIT;
        }

        // The stencil aspect, alone or with depth.
        if (attachment == (name == 0 ? kGlStencil : GL_STENCIL_ATTACHMENT)
            || (name != 0 && attachment == GL_DEPTH_STENCIL_ATTACHMENT)) {
            depth |= VK_IMAGE_ASPECT_STENCIL_BIT;
        }
    }

    discard_attachments(target_of(name), colour, depth);
}

void  // NOLINTNEXTLINE(readability-function-size): glReadPixels, GL's own parameter list
glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* pixels) {
    ++draw_state_changes.state;

    const bool floats = type == GL_FLOAT;
    const auto row = static_cast<std::size_t>(std::max(w, 0)) * (floats ? 16 : 4);
    const auto align = static_cast<std::size_t>(std::max(bindings().pack_alignment, 1));

    // Only RGBA, as bytes or floats.
    if (w <= 0 || h <= 0 || format != GL_RGBA || (type != GL_UNSIGNED_BYTE && !floats)
        || !read_area(
            g->state.read_framebuffer,
            {x, y, w, h},
            {.floats = floats, .pitch = (row + align - 1) / align * align},
            pixels
        )) {
        refuse(Refusal::Format);
    }
}

void glRenderbufferStorageMultisample(
    GLenum, GLsizei samples, GLenum format, GLsizei w, GLsizei h
) {
    ++draw_state_changes.state;

    Renderbuffer* r = g->renderbuffers.find(bindings().renderbuffer);
    const auto known = gl::format_of(format);

    // No renderbuffer bound, or a format the renderer does not know.
    if (r == nullptr || !known) {
        return;
    }

    VkSampleCountFlagBits count = VK_SAMPLE_COUNT_1_BIT;

    // The largest power of two up to 64 that is not more than the samples asked for.
    for (int c = 64; c > 1; c >>= 1) {
        // The first count from the top that fits is taken.
        if (samples >= c) {
            count = static_cast<VkSampleCountFlagBits>(c);
            break;
        }
    }

    retire(std::move(r->image));
    r->image = make_image(vk::detail::format_of(*known), w, h, 1, count);
}

}  // namespace openrac::gl
