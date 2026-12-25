// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The vertex shader of a pass over the whole target: one triangle that covers it, no buffers.

#pragma once

namespace openrac::shader_sources::fullscreen {

// Draw 3 vertices; `v_uv` runs 0 to 1 over the target.
inline constexpr const char* kVertex = R"glsl(#version 410 core

out vec2 v_uv;

void main() {
    const vec2 corners[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    v_uv = corners[gl_VertexID] * 0.5 + 0.5;
    gl_Position = vec4(corners[gl_VertexID], 0.0, 1.0);
}
)glsl";

}  // namespace openrac::shader_sources::fullscreen
