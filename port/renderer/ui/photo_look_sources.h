// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look GLSL, shared by runtime UI drawing and the build-time shader compiler.

#pragma once

namespace openrac::shader_sources::renderer_ui_photo_look {
inline constexpr const char* kVertex = R"glsl(#version 410 core

out vec2 v_uv;

void main() {
    const vec2 corners[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    v_uv = corners[gl_VertexID] * 0.5 + 0.5;
    gl_Position = vec4(corners[gl_VertexID], 0.0, 1.0);
}
)glsl";

inline constexpr const char* kFragment = R"glsl(#version 410 core

in vec2 v_uv;

uniform sampler2D tex_T0;     // the picture as it was drawn
uniform vec2 texel;           // one texel, in texture units
uniform float aspect;         // the picture's width over its height

uniform vec4 tone;            // exposure (a factor), contrast, highlights, shadows (-1 to 1)
uniform vec4 colour;          // saturation, temperature, tint (-1 to 1), filter strength (0 to 1)
uniform vec3 filter_r;        // the filter's colour matrix, by rows
uniform vec3 filter_g;
uniform vec3 filter_b;
uniform vec4 filter_extra;    // added colour (rgb), grey (0 to 1)
uniform vec2 filter_more;     // fade (lifted blacks), posterize steps (0 none)
uniform vec2 isolate;         // hue kept (0 to 1), on (0 or 1)
uniform vec4 finish;          // vignette, grain, sharpen, chromatic aberration (0 to 1)
uniform vec4 blur;            // mode (0 off, 1 tilt-shift, 2 round), strength, focus band size, 0
uniform vec2 focus;           // the sharp point, in picture units
uniform vec4 light;           // shade lift, light strength, wash amount, glow (-1 to 1 or 0 to 1)
uniform vec3 light_colour;    // the light's colour, white for the game's
uniform vec2 light_dir;       // the wash's direction across the picture (a unit vector)
uniform vec4 bars;            // left, right, bottom, top: share of the picture covered
uniform vec4 border;          // rgb, width (share of the height)
uniform float seed;           // the grain's pattern

out vec4 out_colour;

const float kGoldenAngle = 2.39996323;

float luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 rgb_to_hsv(vec3 c) {
    vec4 k = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 p = mix(vec4(c.bg, k.wz), vec4(c.gb, k.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-6)), d / (q.x + 1e-6), q.x);
}

// How far the point is from the sharp area: 0 sharp, 1 fully blurred.
float defocus(vec2 uv) {
    // Tilt-shift: a sharp band across the picture at the focus height.
    if (blur.x < 1.5) {
        return clamp((abs(uv.y - focus.y) - blur.z) / max(blur.z, 0.02), 0.0, 1.0);
    }
    // Round: a sharp circle round the focus point.
    vec2 d = (uv - focus) * vec2(aspect, 1.0);
    return clamp((length(d) - blur.z) / max(blur.z, 0.02), 0.0, 1.0);
}

// The picture at `uv` through the lens: spread over a disk when out of focus, colours split at
// the edges by the aberration.
vec3 lens(vec2 uv) {
    vec2 centre = uv - 0.5;
    float split = finish.w * 0.006 * dot(centre, centre) * 4.0;
    float radius = blur.x > 0.5 ? blur.y * 0.02 * defocus(uv) : 0.0;
    // In focus: one read, with the colours split.
    if (radius <= 0.0005) {
        return vec3(
            texture(tex_T0, uv + centre * split).r,
            texture(tex_T0, uv).g,
            texture(tex_T0, uv - centre * split).b
        );
    }
    // Out of focus: 24 reads on a golden-angle spiral, bright ones weighed more (bokeh).
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int i = 0; i < 24; ++i) {
        float r = sqrt((float(i) + 0.5) / 24.0) * radius;
        float a = float(i) * kGoldenAngle;
        vec2 o = vec2(cos(a), sin(a)) * r * vec2(1.0 / aspect, 1.0);
        vec3 c = vec3(
            texture(tex_T0, uv + o + centre * split).r,
            texture(tex_T0, uv + o).g,
            texture(tex_T0, uv + o - centre * split).b
        );
        float w = 1.0 + 4.0 * smoothstep(0.7, 1.0, luma(c));
        sum += c * w;
        weights += w;
    }
    return sum / weights;
}

void main() {
    vec2 uv = v_uv;
    vec3 c = lens(uv);

    // Sharpen: the picture less a little of its neighbours.
    if (finish.z > 0.0 && blur.x < 0.5) {
        vec3 around = texture(tex_T0, uv + vec2(texel.x, 0.0)).rgb
                      + texture(tex_T0, uv - vec2(texel.x, 0.0)).rgb
                      + texture(tex_T0, uv + vec2(0.0, texel.y)).rgb
                      + texture(tex_T0, uv - vec2(0.0, texel.y)).rgb;
        c = max(c + (c - around * 0.25) * finish.z * 1.5, vec3(0.0));
    }

    // Glow: the bright parts spread round them.
    if (light.w > 0.0) {
        vec3 bright = vec3(0.0);
        for (int i = 0; i < 12; ++i) {
            float a = float(i) * kGoldenAngle;
            vec2 o = vec2(cos(a), sin(a)) * (0.004 + 0.012 * float(i) / 12.0) * vec2(1.0 / aspect, 1.0);
            vec3 s = texture(tex_T0, uv + o).rgb;
            bright += max(s - 0.6, vec3(0.0));
        }
        c += bright / 12.0 * light.w * 2.5;
    }

    // Exposure, then the light: its strength on the bright tones, the shade lift on the dark ones,
    // its colour over the bright ones.
    c *= tone.x;
    float l = luma(c);
    c *= 1.0 + light.y * smoothstep(0.3, 0.9, l);
    c += light.x * 0.25 * (1.0 - smoothstep(0.0, 0.45, l));
    c = mix(c, c * light_colour, smoothstep(0.15, 0.8, l));
    // The wash: a soft light from one side of the picture.
    float side = dot(uv - 0.5, light_dir) + 0.5;
    c += light_colour * light.z * 0.35 * smoothstep(0.3, 1.0, side) * (0.4 + 0.6 * l);

    // Highlights and shadows, then contrast round the middle grey.
    l = luma(c);
    c += c * tone.z * 0.6 * smoothstep(0.5, 1.0, l);
    c += tone.w * 0.3 * (1.0 - smoothstep(0.0, 0.5, l));
    c = (c - 0.5) * (1.0 + tone.y) + 0.5;

    // Temperature (orange to blue) and tint (green to magenta).
    c *= vec3(1.0 + colour.y * 0.2, 1.0 - colour.z * 0.15, 1.0 - colour.y * 0.2);
    c *= vec3(1.0 + colour.z * 0.08, 1.0, 1.0 + colour.z * 0.08);

    // Saturation.
    l = luma(c);
    c = mix(vec3(l), c, 1.0 + colour.x);

    // The filter: its colour matrix, grey, fade and posterize, mixed in by its strength.
    vec3 f = vec3(dot(filter_r, c), dot(filter_g, c), dot(filter_b, c)) + filter_extra.rgb;
    f = mix(f, vec3(luma(f)), filter_extra.a);
    f = mix(vec3(filter_more.x), vec3(1.0), clamp(f, 0.0, 1.0));
    // Posterize: few steps a channel, as a comic's print.
    if (filter_more.y > 0.5) {
        f = floor(f * filter_more.y + 0.5) / filter_more.y;
    }
    c = mix(c, f, colour.w);

    // Colour isolation: the picked hue kept, the rest grey.
    if (isolate.y > 0.5) {
        vec3 hsv = rgb_to_hsv(clamp(c, 0.0, 1.0));
        float d = abs(hsv.x - isolate.x);
        d = min(d, 1.0 - d);
        float keep = (1.0 - smoothstep(0.04, 0.09, d)) * smoothstep(0.15, 0.3, hsv.y);
        c = mix(vec3(luma(c)), c, keep);
    }

    // Vignette: the corners darker.
    vec2 v = (uv - 0.5) * vec2(aspect, 1.0) / max(aspect, 1.0);
    c *= 1.0 - finish.x * smoothstep(0.25, 0.75, length(v) * 1.2);

    // Grain: noise that changes with the seed, stronger in the middle tones.
    float n = fract(sin(dot(gl_FragCoord.xy + seed, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    l = luma(c);
    c += n * finish.y * 0.18 * (1.0 - abs(l - 0.5) * 1.2);

    c = clamp(c, 0.0, 1.0);

    // The frame round the photo, inside the crop, then the crop's bars.
    vec2 kept = 1.0 - vec2(bars.x + bars.y, bars.z + bars.w);
    vec2 cu = (uv - vec2(bars.x, bars.z)) / max(kept, vec2(1e-4));
    vec2 edge = min(cu, 1.0 - cu) * vec2(aspect * kept.x / max(kept.y, 1e-4), 1.0);
    if (min(edge.x, edge.y) < border.w) {
        c = border.rgb;
    }
    if (uv.x < bars.x || uv.x > 1.0 - bars.y || uv.y < bars.z || uv.y > 1.0 - bars.w) {
        c = vec3(0.0);
    }
    out_colour = vec4(c, 1.0);
}
)glsl";
}  // namespace openrac::shader_sources::renderer_ui_photo_look
