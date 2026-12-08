// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

vec2 glass_weights(float fresnel, float transmission, float strength, float opacity) {
    float reflected = fresnel * opacity * min(strength, 1.);
    float tinted = (1. - transmission) * (1. - reflected);
    return vec2(reflected, tinted);
}

// Return linear straight-alpha colour, leaving clear transmission to framebuffer blending.
vec4 glass_composite(vec3 reflection, vec3 tint, vec2 weights, float coverage) {
    float opacity = weights.x + weights.y;
    return vec4((reflection + tint * weights.y) / max(opacity, 1e-5),
                opacity * clamp(coverage, 0., 1.));
}
