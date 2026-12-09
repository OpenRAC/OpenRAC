// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The off-screen render target's code (framebuffer.h): making its colour and depth storage
// (multisampled when asked), resolving the samples, reading the pixels back, and scaling the
// picture into another framebuffer.

#include "renderer/gl/framebuffer.h"

#include <algorithm>
#include <format>

#include "renderer/frame/colour_transfer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/precise_depth.h"

namespace openrac::renderer {

using namespace openrac::gl;

namespace {

// Attaches implicit MSAA storage to the bound renderbuffer and framebuffer. A rejected colour
// attachment can leave a complete depth-only framebuffer, so completeness alone is insufficient.
bool attach_implicit_samples(
    GLuint colour, GLenum depth_format, GLsizei samples, GLsizei width, GLsizei height
) {
    glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER, samples, depth_format, width, height);

    // Do not attempt the colour attachment if the depth allocation already failed.
    if (glGetError() != GL_NO_ERROR) {
        return false;
    }

    glFramebufferTexture2DMultisampleEXT(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0, samples
    );

    return glGetError() == GL_NO_ERROR;
}

}  // namespace

bool precise_depth() {
    return glClipControl != nullptr;
}

// release() frees the GL objects while the context exists.
FrameBuffer::~FrameBuffer() = default;

int FrameBuffer::max_samples() {
    static int most = 0;

    // The driver is asked once; the answer is kept for every later target.
    if (most == 0) {
        GLint value = 1;

        glGetIntegerv(GL_MAX_SAMPLES, &value);
        most = std::max(1, static_cast<int>(value));
    }

    return most;
}

void FrameBuffer::allocate_colour(bool float_colour) {
    const GLenum colour_format = float_colour ? GL_RGBA16F : GL_RGBA8;

    glGenTextures(1, &m_colour);
    glBindTexture(GL_TEXTURE_2D, m_colour);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        static_cast<GLint>(colour_format),
        m_width,
        m_height,
        0,
        GL_RGBA,
        float_colour ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE,
        nullptr
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_LINEAR));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_LINEAR));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
bool FrameBuffer::create(
    int width, int height, std::string& error, int samples, bool texture_depth, bool float_colour
) {
    return create_target(
        {width, height, samples, texture_depth, float_colour}, error, ResolveMode::AllowImplicit
    );
}

void FrameBuffer::attach_explicit_samples(GLenum colour_format, GLenum depth_format) {
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, depth_format, m_width, m_height);
    glGenRenderbuffers(1, &m_multisample);
    glBindRenderbuffer(GL_RENDERBUFFER, m_multisample);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_samples, colour_format, m_width, m_height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_multisample);
}

void FrameBuffer::attach_single_sample(bool texture_depth, bool float_depth, GLenum depth_format) {
    // A sampleable depth is a texture; otherwise the renderbuffer bound before gets one sample.
    if (texture_depth) {
        glGenTextures(1, &m_depth);
        glBindTexture(GL_TEXTURE_2D, m_depth);
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            depth_format,
            m_width,
            m_height,
            0,
            GL_DEPTH_STENCIL,
            float_depth ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : GL_UNSIGNED_INT_24_8,
            nullptr
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
        glRenderbufferStorage(GL_RENDERBUFFER, depth_format, m_width, m_height);
    }

    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_colour, 0);
}

bool FrameBuffer::begin_target(const TargetRequest& request, std::string& error) {
    release();
    m_width = request.width;
    m_height = request.height;
    m_samples = std::clamp(request.samples, 1, max_samples());
    m_float = request.float_colour;
    allocate_colour(request.float_colour);
    m_texture_depth = request.texture_depth;

    // Only a single-sample depth can be a texture, so a multisampled one is refused.
    if (request.texture_depth && m_samples != 1) {
        error = "sampleable depth requires a single-sample target";
        release();
        return false;
    }

    // A depth that is not sampled lives in a renderbuffer, bound here for the storage calls below.
    if (!request.texture_depth) {
        glGenRenderbuffers(1, &m_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, m_depth);
    }

    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);

    return true;
}

GLenum FrameBuffer::attach_depth_and_check(bool texture_depth) {
    // The depth attaches as whichever object was made for it.
    if (texture_depth) {
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, m_depth, 0
        );
    } else {
        glFramebufferRenderbuffer(
            GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_depth
        );
    }

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

    // A multisampled target gets a second framebuffer holding the colour texture to resolve into.
    if (status == GL_FRAMEBUFFER_COMPLETE && m_samples > 1) {
        glGenFramebuffers(1, &m_resolve);
        glBindFramebuffer(GL_FRAMEBUFFER, m_resolve);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_colour, 0);
        status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    return status;
}

bool FrameBuffer::create_target(
    const TargetRequest& request, std::string& error, ResolveMode resolve_mode
) {
    // A refused request has its error set and holds nothing.
    if (!begin_target(request, error)) {
        return false;
    }

    const GLenum colour_format = request.float_colour ? GL_RGBA16F : GL_RGBA8;
    const bool float_depth = precise_depth();
    const GLenum depth_format = float_depth ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8;

    // On a tiled GPU with GL_EXT_multisampled_render_to_texture (a phone's) the samples never
    // leave the GPU's tile memory: they are resolved into the colour texture as each tile is
    // written out, and the depth's samples are not written at all. A multisampled buffer instead
    // writes every sample to memory and reads it back for the resolve, four times a plain frame's
    // traffic at 4x, each frame. A second framebuffer holds the same texture with one sample, for
    // reading and copying what was drawn.
    m_implicit = m_samples > 1 && resolve_mode == ResolveMode::AllowImplicit
                 && glFramebufferTexture2DMultisampleEXT != nullptr
                 && glRenderbufferStorageMultisampleEXT != nullptr;

    // The implicit path falls back to an explicit resolve when the driver rejects its attachments.
    if (m_implicit) {
        // AMD ES can reject the colour attachment despite advertising the extension.
        if (!attach_implicit_samples(m_colour, depth_format, m_samples, m_width, m_height)) {
            return create_target(request, error, ResolveMode::ExplicitOnly);
        }
    } else if (m_samples > 1) {
        attach_explicit_samples(colour_format, depth_format);
    } else {
        attach_single_sample(request.texture_depth, float_depth, depth_format);
    }

    const GLenum status = attach_depth_and_check(request.texture_depth);

    // A driver can still refuse the implicit form here, so retry with an explicit resolve.
    if (status != GL_FRAMEBUFFER_COMPLETE && m_implicit) {
        return create_target(request, error, ResolveMode::ExplicitOnly);
    }

    // Any other incomplete target is an error, and its objects are freed.
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        error = std::format(
            "framebuffer {}x{} with {} sample(s) incomplete ({:#x})",
            request.width,
            request.height,
            m_samples,
            status
        );
        release();
        return false;
    }

    return true;
}

bool FrameBuffer::create_colour(int width, int height, std::string& error) {
    release();
    m_width = width;
    m_height = height;
    allocate_colour(false);
    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_colour, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // A target the driver will not complete is an error, and its objects are freed.
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        error =
            std::format("colour-only framebuffer {}x{} incomplete ({:#x})", width, height, status);
        release();
        return false;
    }

    return true;
}

bool FrameBuffer::create_depth(int width, int height, std::string& error) {
    release();
    m_width = width;
    m_height = height;
    m_texture_depth = true;
    glGenTextures(1, &m_depth);
    glBindTexture(GL_TEXTURE_2D, m_depth);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_DEPTH_COMPONENT32F,
        width,
        height,
        0,
        GL_DEPTH_COMPONENT,
        GL_FLOAT,
        nullptr
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_depth, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // A target the driver will not complete is an error, and its objects are freed.
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        error =
            std::format("depth-only framebuffer {}x{} incomplete ({:#x})", width, height, status);
        release();
        return false;
    }

    return true;
}

void FrameBuffer::release() {
    // Each object exists only if a create made it; 0 means there is nothing to free.
    if (m_framebuffer != 0) {
        glDeleteFramebuffers(1, &m_framebuffer);
        m_framebuffer = 0;
    }

    // The resolve framebuffer exists only for a multisampled target.
    if (m_resolve != 0) {
        glDeleteFramebuffers(1, &m_resolve);
        m_resolve = 0;
    }

    // A depth-only target has no colour texture.
    if (m_colour != 0) {
        glDeleteTextures(1, &m_colour);
        m_colour = 0;
    }

    // A colour-only target has no depth.
    if (m_depth != 0) {
        // The depth was made as a texture or as a renderbuffer, and each has its own delete.
        if (m_texture_depth) {
            glDeleteTextures(1, &m_depth);
        } else {
            glDeleteRenderbuffers(1, &m_depth);
        }

        m_depth = 0;
    }

    // The multisampled colour buffer exists only for an explicit resolve.
    if (m_multisample != 0) {
        glDeleteRenderbuffers(1, &m_multisample);
        m_multisample = 0;
    }

    m_texture_depth = false;
    m_samples = 1;
    m_implicit = false;
    m_samples_let_go = false;
    m_width = 0;
    m_height = 0;
}

unsigned FrameBuffer::resolved() const {
    // With one sample a pixel the target is its own resolved form.
    if (m_resolve == 0) {
        return m_framebuffer;
    }

    // The colour texture already holds the resolved colour; no copy is needed.
    if (m_implicit || m_samples_let_go) {
        return m_resolve;  // the texture holds the resolved colour already
    }

    blit_colour(
        "framebuffer resolve",
        m_framebuffer,
        m_resolve,
        {{0, 0}, {m_width, m_height}, {0, 0}, {m_width, m_height}},
        true
    );

    return m_resolve;
}

void FrameBuffer::restore_samples() {
    // The samples still hold the frame unless they were let go.
    if (!m_samples_let_go) {
        return;
    }

    m_samples_let_go = false;
    // As blit_to: neither the scissor nor the colour mask applies to a copy.
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_resolve);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
    glBlitFramebuffer(
        0, 0, m_width, m_height, 0, 0, m_width, m_height, GL_COLOR_BUFFER_BIT, GL_NEAREST
    );
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
}

std::vector<std::uint8_t> read_rgba(unsigned framebuffer, int width, int height) {
    // There is no image to read until a target has been sized.
    if (width <= 0 || height <= 0) {
        return {};
    }

    const auto row = static_cast<std::size_t>(width) * 4;
    std::vector<std::uint8_t> pixels(row * static_cast<std::size_t>(height));

    read_colour(framebuffer, width, height, pixels);

    // GL's rows run bottom to top.
    for (int y = 0; y < height / 2; ++y) {
        auto top = pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * row);

        auto bottom = pixels.begin()
                      + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(height - 1 - y) * row);
        std::swap_ranges(top, top + static_cast<std::ptrdiff_t>(row), bottom);
    }

    return pixels;
}

std::vector<std::uint8_t> FrameBuffer::read_rgba() const {
    return renderer::read_rgba(resolved(), m_width, m_height);
}

void FrameBuffer::blit_to(unsigned target, int dst_width, int dst_height) const {
    // A multisampled target copies to one of another size only through its resolved colour.
    const unsigned source =
        m_implicit || m_samples_let_go
                || (m_samples > 1 && (dst_width != m_width || dst_height != m_height))
            ? resolved()
            : m_framebuffer;
    blit_colour(
        "framebuffer copy",
        source,
        target,
        {{0, 0},
         {m_width, m_height},
         {0, 0},
         {dst_width, dst_height},
         dst_width != m_width || dst_height != m_height}
    );
}

}  // namespace openrac::renderer
