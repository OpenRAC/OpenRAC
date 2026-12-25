#version 410 core
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Opaque velocities point from current unjittered UV to previous unjittered UV, in render pixels.
in vec2 v_uv;
in float v_alpha;
in vec4 v_current;
in vec4 v_previous;
flat in int v_glow;
uniform sampler2D tex_T0;
flat in float v_instance_alpha;
flat in float v_reactive;
uniform float material_alpha;
uniform vec2 render_size;
layout(location=0) out vec4 velocity;
void main() {
    // Read before the fur's discard: the picture's level comes from the neighbouring pixels.
    float texel_alpha = texture(tex_T0, v_uv).a;
#ifdef OPENRAC_HERO_FUR
    if (fur_shell_reject(hero_fur_map, v_uv, v_hero_fur)) discard;
#endif
    if (v_glow != 0 || texel_alpha * v_alpha * v_instance_alpha * material_alpha < 0.99) {
        discard;
    }
    bool valid = v_previous.w > 0 && v_current.w > 0;
    vec2 motion = valid ? (v_previous.xy / v_previous.w - v_current.xy / v_current.w)
                         * 0.5 * render_size : vec2(0);
    velocity = vec4(motion, valid ? v_reactive : 1, 0);
}
