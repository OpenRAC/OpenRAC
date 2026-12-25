#version 410 core

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A screen effect's pass (polaris/features/effects/screen_effect.h): one triangle over the whole target,
// `uv` 0 to 1 across it.
uniform float layer_depth;  // the triangle's clip depth: a depth-weighted mix's layer, else 0
out vec2 uv;
void main() {
    vec2 corner = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    uv = corner;
    gl_Position = vec4(corner * 2.0 - 1.0, layer_depth, 1.0);
}
