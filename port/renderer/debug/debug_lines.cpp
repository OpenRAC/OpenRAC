// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// DebugLines: shared line upload and reversed-depth wireframe drawing for lighting diagnostics.

#include "renderer/debug/debug_lines.h"

#include <array>
#include <cstddef>
#include <utility>

#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {
// Hidden edges remain legible without competing with visible edges.
constexpr float kHiddenAlpha = .18f;
}  // namespace

DebugLines::~DebugLines() {
    release();
}

void DebugLines::set_vertices(std::vector<DebugLineVertex> vertices) {
    m_vertices = std::move(vertices);
    m_uploaded = false;
}

void DebugLines::upload() {
    using namespace openrac::gl;

    // Moving the player inside the same volumes does not require another upload.
    if (m_uploaded) {
        return;
    }

    glBindBuffer(GL_ARRAY_BUFFER, m_buffer);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(m_vertices.size() * sizeof(DebugLineVertex)),
        m_vertices.data(),
        GL_DYNAMIC_DRAW
    );
    m_uploaded = true;
}

bool DebugLines::prepare(std::string& error) {
    using namespace openrac::gl;

    // Shader compilation is deferred until the overlay is requested.
    if (m_shader.id() != 0) {
        return true;
    }

    // A shader that fails to build leaves the overlay undrawn; `error` says why.
    if (!m_shader.build(
            "world debug lines", shaders::debug_lines_vert, shaders::debug_lines_frag, error
        )) {
        return false;
    }

    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_buffer);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_buffer);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(DebugLineVertex), nullptr);
    glEnableVertexAttribArray(1);
    // The byte offset describes an interleaved GPU vertex, not a CPU pointer to dereference.
    glVertexAttribPointer(
        1,
        3,
        GL_FLOAT,
        GL_FALSE,
        sizeof(DebugLineVertex),
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a byte offset in this pointer.
        reinterpret_cast<const void*>(offsetof(DebugLineVertex, colour))
    );

    return true;
}

bool DebugLines::draw(
    const renderer::FrameInput& input, renderer::RenderState& state, std::string& error
) {
    using namespace openrac::gl;

    // Empty diagnostics create no GPU objects or draw calls.
    if (m_vertices.empty()) {
        return true;
    }

    // Without a shader and buffers there is nothing to draw with.
    if (!prepare(error)) {
        return false;
    }

    upload();
    glBindVertexArray(m_vao);
    m_shader.use();
    const auto matrix = renderer::multiply(input.camera.projection, input.camera.view);

    glUniformMatrix4fv(m_shader.uniform("view_projection"), 1, GL_FALSE, matrix.data());
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    // Reversed depth separates faint hidden edges from opaque visible edges without changing world
    // depth.
    const RasterBuffer geometry{m_buffer, m_vertices.size() * sizeof(DebugLineVertex)};

    raster_pass(
        "viewer debug lines",
        state.target,
        {{&geometry, 1}, {}, ColourAttachments::ColourDepthRead},
        [&] {
            glDepthFunc(GL_LESS);
            glUniform1f(m_shader.uniform("debug_alpha"), kHiddenAlpha);
            glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_vertices.size()));
            glDepthFunc(GL_GEQUAL);
            glUniform1f(m_shader.uniform("debug_alpha"), 1);
            glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(m_vertices.size()));
        }
    );
    state.stats.draw_calls += 2;
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    return true;
}

void DebugLines::release() {
    using namespace openrac::gl;
    m_shader.release();

    // Explicit scene release normally clears these before destruction or a level change.
    if (m_vao != 0) {
        glDeleteVertexArrays(1, &m_vao);
    }

    // The endpoint buffer exists only once prepare() has made it.
    if (m_buffer != 0) {
        glDeleteBuffers(1, &m_buffer);
    }

    m_vao = 0;
    m_buffer = 0;
    m_vertices.clear();
    m_uploaded = false;
}
}  // namespace openrac::renderer
