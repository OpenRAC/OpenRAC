// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's depth blur GLSL, shared by the renderer and the build-time shader compiler.

#pragma once

#include <string>

#include "polaris/core/fullscreen_sources.h"

namespace openrac::shader_sources::renderer_effects_photo_dof {

// Both passes draw the one full-screen triangle.
inline constexpr const char* kVertex = fullscreen::kVertex;

// The focus pull: the distance at the focus point, eased from the last frame's (a 1x1 picture
// holding its log2), so a new focus slides there as a lens's does.
inline constexpr const char* kFocusHead = R"glsl(#version 410 core

in vec2 v_uv;
out vec4 frag;

uniform sampler2D tex_T0;  // the picture's depth
uniform sampler2D tex_T1;  // the last frame's focus
uniform vec4 lens;         // the projection's z terms: [2][2], [2][3], [3][2], [3][3]
uniform vec2 focus;        // the focus point, in texture units
uniform vec2 texel;        // one texel of the depth, in texture units
uniform float follow;      // the share of the way to go this frame (1: at once)

)glsl";
// The focus pull's main, after kViewDistance.
inline constexpr const char* kFocusMain = R"glsl(
void main() {
    // Five points round the focus, in log space: a thin edge under it does not throw it off.
    float sum = 0.0;
    const vec2 around[5] = vec2[5](vec2(0.0), vec2(3.0, 0.0), vec2(-3.0, 0.0), vec2(0.0, 3.0),
                                   vec2(0.0, -3.0));
    for (int i = 0; i < 5; ++i) {
        sum += log2(view_distance(texture(tex_T0, focus + around[i] * texel).r));
    }
    float now = sum / 5.0;
    float last = texture(tex_T1, vec2(0.5)).r;
    frag = vec4(mix(last, now, follow), 0.0, 0.0, 1.0);
}
)glsl";

// The blur: each pixel's blur circle from its distance to the focus (a thin lens: |1 - focus /
// distance|), gathered on a golden-angle disc. A nearer blurred pixel spreads over a sharp one
// behind it; a farther one never over a nearer one. Bright points bloom into round bokeh.
inline constexpr const char* kBlurHead = R"glsl(#version 410 core

in vec2 v_uv;
out vec4 frag;

uniform sampler2D tex_T0;  // the picture as it was drawn
uniform sampler2D tex_T1;  // the picture's depth
uniform sampler2D tex_T2;  // the focus (the log2 of its distance)
uniform vec4 lens;         // the projection's z terms: [2][2], [2][3], [3][2], [3][3]
uniform vec2 texel;        // one texel, in texture units
uniform float radius;      // the widest blur circle's radius, in pixels
uniform float range;       // the sharp part's depth, a share of the focus distance

const int kTaps = 64;
const int kRing = 12;
const float kGolden = 2.39996323;

)glsl";
// The blur's main, after kViewDistance.
inline constexpr const char* kBlurMain = R"glsl(
// The blur circle's radius in pixels, for a point `z` away.
float circle(float z, float focus) {
    float off = abs(1.0 - focus / z);
    return radius * clamp((off - range) / (0.5 + range), 0.0, 1.0);
}

float luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main() {
    float focus = exp2(texture(tex_T2, vec2(0.5)).r);
    float cz = view_distance(texture(tex_T1, v_uv).r);
    float cc = circle(cz, focus);

    // How far to gather: this pixel's circle, or a nearer blurred one's that reaches it.
    float reach = cc;
    for (int i = 0; i < kRing; ++i) {
        float a = float(i) * 6.2831853 / float(kRing);
        for (int k = 1; k <= 2; ++k) {
            float r = radius * float(k) * 0.5;
            vec2 at = v_uv + vec2(cos(a), sin(a)) * r * texel;
            float tz = view_distance(textureLod(tex_T1, at, 0.0).r);
            float tc = circle(tz, focus);
            reach = tz < cz && tc >= r ? max(reach, tc) : reach;
        }
    }
    vec4 centre = texture(tex_T0, v_uv);
    if (reach < 0.5) {
        frag = centre;
        return;
    }

    // A turn per pixel hides the disc's pattern as fine noise.
    float turn = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    vec3 sum = centre.rgb;
    float total = 1.0;
    for (int i = 0; i < kTaps; ++i) {
        float r = sqrt((float(i) + 0.5) / float(kTaps)) * reach;
        float a = float(i) * kGolden + turn;
        vec2 at = v_uv + vec2(cos(a), sin(a)) * r * texel;
        vec3 c = textureLod(tex_T0, at, 0.0).rgb;
        float tz = view_distance(textureLod(tex_T1, at, 0.0).r);
        float tc = circle(tz, focus);
        // Behind this pixel: its blur stops at this pixel's own.
        tc = tz > cz ? min(tc, cc) : tc;
        float w = smoothstep(r - 1.0, r + 1.0, tc);
        // Bright points weigh more: round bokeh.
        w *= 1.0 + 3.0 * max(luma(c) - 0.65, 0.0);
        sum += c * w;
        total += w;
    }
    frag = vec4(sum / total, centre.a);
}
)glsl";

// The distance from the eye of a depth texel (`lens` holds the projection's z terms); both passes
// use it.
inline constexpr const char* kViewDistance = R"glsl(
float view_distance(float depth) {
    float ndc = depth * 2.0 - 1.0;
    float z = abs((lens.z - ndc * lens.w) / (ndc * lens.y - lens.x));
    return z > 0.01 && z < 65536.0 ? z : 65536.0;
}
)glsl";

// The focus pull's program.
inline const std::string kFocusFragment = std::string(kFocusHead) + kViewDistance + kFocusMain;

// The blur's program.
inline const std::string kFragment = std::string(kBlurHead) + kViewDistance + kBlurMain;

}  // namespace openrac::shader_sources::renderer_effects_photo_dof
