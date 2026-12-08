// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's depth blur of photo_dof.h: the focus pull into a 1x1 target, then the blur.

#include "renderer/effects/photo_dof.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/effects/photo_dof_sources.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"

namespace openrac::renderer {
using namespace openrac::gl;
using namespace openrac::shader_sources::renderer_effects_photo_dof;

namespace {
constexpr float kWidest = 0.03f;    // the widest blur circle's radius, a share of the height
constexpr float kFocusRate = 7.0f;  // how fast the focus pulls to a new distance, per second
}  // namespace

PhotoDof::~PhotoDof() {
    release();
}

void PhotoDof::release() {
    m_copy.release();
    m_out.release();
    m_focus[0].release();
    m_focus[1].release();
    m_focus_shader.release();
    m_shader.release();

    // Its vertex array, once made.
    if (m_vao) {
        glDeleteVertexArrays(1, &m_vao);
    }

    m_vao = 0;
    m_focus_known = false;
    m_failed = false;
}

bool PhotoDof::prepare(const FrameBuffer& output) {
    std::string error;

    const bool built =
        (m_shader.id() || m_shader.build("Photo depth blur", kVertex, kFragment, error))
        && (m_focus_shader.id()
            || m_focus_shader.build("Photo focus", kVertex, kFocusFragment, error));
    const bool sized =
        built
        && ((m_copy.width() == output.width() && m_copy.height() == output.height()
             && m_copy.float_colour() == output.float_colour())
            || m_copy
                   .create(output.width(), output.height(), error, 1, false, output.float_colour()))
        && ((m_out.width() == output.width() && m_out.height() == output.height()
             && m_out.float_colour() == output.float_colour())
            || m_out
                   .create(output.width(), output.height(), error, 1, false, output.float_colour()))
        && (m_focus[0].id() || m_focus[0].create(1, 1, error, 1, false, true))
        && (m_focus[1].id() || m_focus[1].create(1, 1, error, 1, false, true));

    // Without its shaders or targets the picture stays as drawn.
    if (!sized) {
        log::error("photo mode: depth blur off: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

void PhotoDof::bind_state() {
    // The first use: its vertex array.
    if (!m_vao) {
        glGenVertexArrays(1, &m_vao);
    }

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(m_vao);
}

void PhotoDof::pull_focus(
    const FrameBuffer& output,
    const std::array<float, 4>& lens,
    std::array<float, 2> focus,
    std::array<float, 2> texel,
    float seconds
) {
    // The focus pull: from the last frame's distance, at once on the first frame.
    const FrameBuffer& last = m_focus[m_focus_now];
    const FrameBuffer& next = m_focus[1 - m_focus_now];

    // The first frame reads a target nothing has written yet: it is cleared first, since Vulkan
    // refuses to sample undefined contents.
    if (!m_focus_known) {
        glBindFramebuffer(GL_FRAMEBUFFER, last.id());
        glViewport(0, 0, 1, 1);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    const float follow =
        m_focus_known ? 1.0f - std::exp(-kFocusRate * std::max(seconds, 0.0f)) : 1.0f;
    m_focus_shader.use();
    glUniform4fv(m_focus_shader.uniform("lens"), 1, lens.data());
    glUniform2f(m_focus_shader.uniform("focus"), focus[0], focus[1]);
    glUniform2f(m_focus_shader.uniform("texel"), texel[0], texel[1]);
    glUniform1f(m_focus_shader.uniform("follow"), follow);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, output.depth_texture());
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, last.colour_texture());
    glBindFramebuffer(GL_FRAMEBUFFER, next.id());
    glViewport(0, 0, 1, 1);
    const RasterTexture focus_reads[2] = {{output.depth_texture()}, {last.colour_texture()}};

    // The pass writes every pixel of its target, so it keeps nothing of what was there.
    raster_pass(
        "photo focus",
        {next.id(), 1, 1},
        {{}, focus_reads, ColourAttachments::ColourOverwrite},
        [] { glDrawArrays(GL_TRIANGLES, 0, 3); }
    );
    m_focus_now = 1 - m_focus_now;
    m_focus_known = true;
}

void PhotoDof::blur(
    FrameBuffer& output,
    const std::array<float, 4>& lens,
    std::array<float, 2> texel,
    float amount,
    float range
) {
    const FrameBuffer& next = m_focus[m_focus_now];

    // The blur: read from a copy, drawn to its own target, copied back (reading the depth too).
    output.blit_to(m_copy.id(), output.width(), output.height());
    m_shader.use();
    glUniform4fv(m_shader.uniform("lens"), 1, lens.data());
    glUniform2f(m_shader.uniform("texel"), texel[0], texel[1]);
    glUniform1f(
        m_shader.uniform("radius"),
        std::clamp(amount, 0.0f, 1.0f) * kWidest * static_cast<float>(output.height())
    );
    glUniform1f(m_shader.uniform("range"), std::max(range, 0.0f));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_copy.colour_texture());
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, output.depth_texture());
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, next.colour_texture());
    glBindFramebuffer(GL_FRAMEBUFFER, m_out.id());
    glViewport(0, 0, output.width(), output.height());
    const RasterTexture reads[3] =
        {{m_copy.colour_texture()}, {output.depth_texture()}, {next.colour_texture()}};
    // The blur also writes every pixel of its own target.
    raster_pass(
        "photo depth blur",
        {m_out.id(), output.width(), output.height()},
        {{}, reads, ColourAttachments::ColourOverwrite},
        [] { glDrawArrays(GL_TRIANGLES, 0, 3); }
    );
    m_out.blit_to(output.id(), output.width(), output.height());
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
void PhotoDof::apply(
    FrameBuffer& output,
    const Mat4& projection,
    float amount,
    float range,
    std::array<float, 2> focus,
    float seconds
) {
    // Off, failed before, or nothing to read.
    if (m_failed || !(amount > 0.0f) || output.width() <= 0 || output.height() <= 0
        || output.depth_texture() == 0) {
        m_focus_known = false;
        return;
    }

    const stats::Scope timing("Photo depth blur", stats::kGpu);

    // Without its shaders or targets the picture stays as drawn.
    if (!prepare(output)) {
        return;
    }

    bind_state();
    const std::array<float, 4> lens{projection[10], projection[11], projection[14], projection[15]};

    const std::array<float, 2> texel{
        1.0f / static_cast<float>(output.width()), 1.0f / static_cast<float>(output.height())
    };

    pull_focus(output, lens, focus, texel, seconds);
    blur(output, lens, texel, amount, range);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

}  // namespace openrac::renderer
