// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The heat haze of haze.h: one quad per patch, reading a copy of the picture.

#include "renderer/effects/haze.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
using namespace openrac::gl;

Haze::~Haze() {
    release();
}

void Haze::release() {
    m_copy.release();
    m_shader.release();

    // The vertex array exists only once a haze has been drawn.
    if (m_vao) {
        glDeleteVertexArrays(1, &m_vao);
    }

    m_vao = 0;
    m_failed = false;
}

bool Haze::prepare(const FrameBuffer& output) {
    std::string error;

    // The shader is built on first use and the copy follows the target's size; a failure turns
    // the haze off for the rest of the run.
    if ((!m_shader.id()
         && !m_shader.build("Heat haze", shaders::haze_vert, shaders::haze_frag, error))
        || ((m_copy.width() != output.width() || m_copy.height() != output.height())
            && !m_copy.create(output.width(), output.height(), error))) {
        log::error("Heat haze disabled: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

void Haze::bind_state(const FrameBuffer& output) {
    glBindFramebuffer(GL_FRAMEBUFFER, output.id());
    glViewport(0, 0, output.width(), output.height());
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(m_vao);
    m_shader.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_copy.colour_texture());
}

void Haze::draw_patches(
    const Mat4& m, std::span<const std::array<float, 5>> patches, float seconds, int height
) {
    // One quad per patch, placed and sized on the screen from the ball in the world.
    for (std::size_t i = 0; i < patches.size(); ++i) {
        const auto& p = patches[i];
        // The ball's centre in clip space; its size on the screen from its distance.
        const float x = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
        const float y = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
        const float w = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];

        // A ball behind or too near the camera, or with no radius or strength, draws nothing.
        if (!(w > 0.05f) || !(p[3] > 0.0f) || !(p[4] > 0.0f)) {
            continue;
        }

        // The projection's scale on x and y: the length of its first two rows' turn part.
        const float sx = std::hypot(m[0], m[4], m[8]);
        const float sy = std::hypot(m[1], m[5], m[9]);
        const float hx = p[3] * sx / w;
        const float hy = p[3] * sy / w;
        const float cx = x / w;
        const float cy = y / w;

        // A ball whose square lies wholly off the screen is skipped.
        if (cx - hx > 1.0f || cx + hx < -1.0f || cy - hy > 1.0f || cy + hy < -1.0f) {
            continue;
        }

        const float pixels = std::min(p[4], 1.0f) * hy * 0.5f * static_cast<float>(height);

        glUniform4f(m_shader.uniform("patch_place"), cx, cy, hx, hy);
        // A 2.399 phase step (about the golden angle in radians) sets the wobbles apart.
        glUniform4f(
            m_shader.uniform("patch_wave"), pixels, seconds, static_cast<float>(i) * 2.399f, 0.0f
        );
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
}

void Haze::apply(
    FrameBuffer& output,
    const Mat4& view_projection,
    std::span<const std::array<float, 5>> patches,
    float seconds
) {
    // A shader that failed to build, no patches or an empty target leave the picture as it is.
    if (m_failed || patches.empty() || output.width() <= 0 || output.height() <= 0) {
        return;
    }

    const stats::Scope timing("Heat haze", stats::kGpu);

    // A shader or copy that could not be made turned the haze off.
    if (!prepare(output)) {
        return;
    }

    // The picture as it is, read through the patches (no feedback on the target).
    output.blit_to(m_copy.id(), output.width(), output.height());

    // The draw has no vertex buffers, but GL core needs a bound vertex array.
    if (!m_vao) {
        glGenVertexArrays(1, &m_vao);
    }

    bind_state(output);
    const RasterTexture copy{m_copy.colour_texture()};
    const RenderTarget target{output.id(), output.width(), output.height()};

    raster_pass("heat haze", target, {{}, {&copy, 1}}, [&] {
        draw_patches(view_projection, patches, seconds, output.height());
    });
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

}  // namespace openrac::renderer
