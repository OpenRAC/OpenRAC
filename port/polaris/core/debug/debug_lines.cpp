// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// DebugLines: shared line upload and reversed-depth wireframe drawing for lighting diagnostics.

#include "polaris/core/debug/debug_lines.h"

#include <array>
#include <cstddef>
#include <span>
#include <utility>

#include "polaris/core/renderer.h"
#include "polaris/gpu/draw.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {
// Hidden edges remain legible without competing with visible edges.
constexpr float kHiddenAlpha = .18f;

// The shader's constants, by its names.
struct Constants {
    Mat4 view_projection{};
    float debug_alpha = 1.0f;
};

constexpr std::array kConstants{
    OPENRAC_GPU_CONSTANT(Constants, view_projection),
    OPENRAC_GPU_CONSTANT(Constants, debug_alpha),
};

// The shader's inputs in a DebugLineVertex.
constexpr std::array kFields{
    gpu::VertexField{0, gpu::VertexFormat::Float3, offsetof(DebugLineVertex, position)},
    gpu::VertexField{1, gpu::VertexFormat::Float3, offsetof(DebugLineVertex, colour)},
};

constexpr gpu::VertexLayout kLayout{kFields, sizeof(DebugLineVertex)};
}  // namespace

DebugLines::~DebugLines() {
    release();
}

void DebugLines::set_vertices(std::vector<DebugLineVertex> vertices) {
    m_vertices = std::move(vertices);
    m_uploaded = false;
}

bool DebugLines::draw(
    const renderer::FrameInput& input, renderer::RenderState& state, std::string& error
) {
    // Empty diagnostics create nothing on the GPU and draw nothing.
    if (m_vertices.empty()) {
        return true;
    }

    // The program is built when the overlay is first asked for; `error` says why it cannot be.
    if (!m_program
        && !m_program.build(
            {"world debug lines", shaders::debug_lines_vert, shaders::debug_lines_frag, kConstants},
            error
        )) {
        return false;
    }

    // Moving the player inside the same volumes does not require another upload.
    if (!m_uploaded) {
        m_buffer.write(std::as_bytes(std::span(m_vertices)), gpu::Usage::Stream);
        m_uploaded = true;
    }

    const Mat4 matrix = renderer::multiply(input.camera.projection, input.camera.view);
    const Constants behind{matrix, kHiddenAlpha};
    const Constants before{matrix, 1.0f};

    const gpu::Draw hidden{
        .program = &m_program,
        .constants = gpu::constants_of(behind),
        .blend = gpu::kOver,
        .topology = gpu::Topology::Lines,
        .geometry = {.layout = &kLayout, .vertices = &m_buffer},
        .count = static_cast<unsigned>(m_vertices.size()),
        .depth = gpu::Compare::Less,
    };
    gpu::Draw visible = hidden;

    // The world's depth separates faint hidden edges from opaque visible edges.
    visible.constants = gpu::constants_of(before);
    visible.depth = gpu::Compare::GreaterEqual;
    const std::array draws{hidden, visible};

    gpu::draw_pass({.name = "viewer debug lines", .target = state.target}, draws);
    state.stats.draw_calls += draws.size();

    return true;
}

void DebugLines::release() {
    m_program.release();
    m_buffer.release();
    m_vertices.clear();
    m_uploaded = false;
}
}  // namespace openrac::renderer
