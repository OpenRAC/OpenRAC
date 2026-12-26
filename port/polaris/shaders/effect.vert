#version 410 core
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effect renderer's vertices: world positions through the game's camera; the rest as the
// direct renderer's (direct.frag shades both).

layout(location = 0) in vec3 position;
layout(location = 1) in vec2 st;
layout(location = 2) in vec4 colour;  // normalised bytes
#ifdef OPENRAC_EFFECT_PAIR
// Location 3 is left to a material's vertex stage (the water's).
layout(location = 4) in float pair;  // 1: the quad samples its batch's second texture (tex_T2)
flat out float v_pair;
#endif

#ifdef OPENRAC_EFFECT_LAYERS
// The mask strip under this one (EffectRenderer, StripLayers): its texture coordinates and alpha.
layout(location = 5) in vec2 mask_st;
layout(location = 6) in float mask_alpha;
out vec2 v_mask_st;
out float v_mask_alpha;  // times w, as v_colour
#endif

uniform mat4 view_projection;
uniform mat4 view;
// A fogged strip's F line (EffectStrip::fog: slope per integer unit of depth, offset, lower and
// upper clamp), as the world programs compute F (world_common.glsl, fog_coefficient).
uniform vec4 fog_line;
// 2: F is fog_line's offset plus its slope over the depth, a line on the screen (EffectStrip::
// fog_inverse). It goes out times w, as v_colour does, and direct.frag cuts it to its bounds.
uniform int fog_enable;
// 1: cut at the near plane (quads, as the game's quad clipper cuts). 0: cut only just in front of
// the camera (strips): the game's strip programs keep geometry nearer than the port's near plane.
uniform int near_cut;

out vec3 v_world;
out vec3 v_stq;
out vec4 v_colour;  // the chip's units: 0..255, 0x80 = 1.0 when modulating
// The GS shades linearly on the screen, GL in the world: v_colour goes out times w and this holds
// w, so v_colour / v_colour_w (direct.frag) is linear on the screen, also where GL cuts a triangle.
out float v_colour_w;
out float v_fog;

void main() {
    v_world = position;
    vec2 uv = st;
    v_colour = colour * 255.0;
#ifdef OPENRAC_EFFECT_PAIR
    v_pair = pair;
#endif
#ifdef OPENRAC_EFFECT_POSITION
    effect_vertex(v_world, uv, v_colour);
#endif
    gl_Position = view_projection * vec4(v_world, 1.0);
    // A little nearer (reversed depth: larger is nearer), about five steps of a 24-bit depth buffer:
    // a strip the game lays on a surface it drew before, a few millimetres apart (Kalebo III's dome
    // glass over its fading panes), passes there as on the GS instead of tearing in and out of it.
    gl_Position.z += 6.0e-7 * gl_Position.w;
    // Drawn with depth clamp, which drops the near and far planes: without a cut, a quad or strip
    // passing the camera stretches over the screen. Quads are cut at the near plane (z = w here),
    // strips just in front of the camera, so a liquid near it reaches the screen's edge.
    gl_ClipDistance[0] = near_cut != 0 ? gl_Position.w - gl_Position.z : gl_Position.w - 1.0e-3;
    v_colour *= gl_Position.w;
    v_colour_w = gl_Position.w;
#ifdef OPENRAC_OCEAN_SPECTRUM
    // The ocean extends beyond the world camera's far plane at clear depth.
    if (water_mesh != 0 && gl_Position.w > 0.)
        gl_Position.z = max(gl_Position.z, -.999999 * gl_Position.w);
#endif
    v_stq = vec3(uv, 1.0);
#ifdef OPENRAC_EFFECT_LAYERS
    v_mask_st = mask_st;
    v_mask_alpha = mask_alpha * 255.0 * gl_Position.w;
#endif
    float depth = -(view * vec4(v_world, 1.0)).z * 1024.0;
    // Between the two intensities whichever is lower: GLSL leaves clamp undefined when the lower
    // bound is above the upper one.
    float lower = min(fog_line.z, fog_line.w), upper = max(fog_line.z, fog_line.w);
    v_fog = fog_enable == 2
                ? (fog_line.y * gl_Position.w + fog_line.x) / 255.0
                : trunc(clamp(depth * fog_line.x + fog_line.y, lower, upper)) / 255.0;
}
