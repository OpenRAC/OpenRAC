// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Mod overlay GLSL shared by runtime drawing and build-time shader enumeration.

#pragma once

namespace openrac::shader_sources::renderer_ui_overlay_draw {
// The vertex shader of what mods draw over the game.
inline constexpr const char* kVertex = R"glsl(#version 410 core

layout(location = 0) in vec2 position;

layout(location = 1) in vec2 uv;

layout(location = 2) in vec4 colour;

out vec2 v_uv;

out vec4 v_colour;

void main() {

    v_uv = uv;

    v_colour = colour;

    gl_Position = vec4(position.x / 256.0 - 1.0, 1.0 - position.y / 224.0, 0.0, 1.0);

}

)glsl";
// The fragment shader of what mods draw over the game.
inline constexpr const char* kFragment = R"glsl(#version 410 core

in vec2 v_uv;

in vec4 v_colour;

uniform sampler2D tex_T0;

out vec4 out_colour;

void main() {

    out_colour = v_colour * texture(tex_T0, v_uv);

}

)glsl";
}  // namespace openrac::shader_sources::renderer_ui_overlay_draw
