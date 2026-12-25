// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look GLSL, shared by runtime UI drawing and the build-time shader compiler.

#pragma once

#include "polaris/core/fullscreen_sources.h"

namespace openrac::shader_sources::renderer_ui_photo_look {
// The vertex shader of photo mode's look, the shared full-screen triangle.
inline constexpr const char* kVertex = fullscreen::kVertex;

// The steps, in order: the lens (blur, aberration, sharpen), then in linear light the glow,
// halation and diffusion, exposure, white balance, the scene light and the filter's channel mix;
// then on display values the film curve, lift and gain, split toning, hue bands, saturation,
// black and white, comic print, colour pop, vignette, grain and the crop's bars.
inline constexpr const char* kFragment = R"glsl(#version 410 core

in vec2 v_uv;

uniform sampler2D tex_T0;     // the picture as it was drawn
uniform vec2 texel;           // one texel, in texture units
uniform float aspect;         // the picture's width over its height
uniform float scale;          // the picture's height over 720: pattern sizes follow it

uniform vec4 tone;            // exposure (a factor), contrast, highlights, shadows (-1 to 1)
uniform vec4 colour;          // saturation, temperature, tint (-1 to 1), 0
uniform vec3 grade_r;         // the filter's channel mix in linear light, by rows
uniform vec3 grade_g;
uniform vec3 grade_b;
uniform vec4 grade_curve;     // film contrast, shoulder, saturation (a factor), vibrance
uniform vec3 grade_lift;      // colour lifted into the blacks
uniform vec3 grade_gain;      // colour the whites are multiplied by
uniform vec3 shadow_tint;     // colour added to the dark tones
uniform vec3 high_tint;       // colour added to the bright tones
uniform vec4 hue_bands;       // greens: hue shift, saturation; blues: hue shift, saturation
uniform vec4 hue_warm;        // oranges: hue shift, saturation; 0, 0
uniform vec4 mono;            // amount, then the black and white channel weights
uniform vec4 mono_tone;       // the toning colour of black and white, posterize amount
uniform vec4 film;            // halation, diffusion, halftone dots, ink outlines
uniform vec4 halation_colour; // rgb, grain size
uniform vec2 isolate;         // hue kept (0 to 1), amount
uniform vec4 finish;          // vignette, grain, sharpen, chromatic aberration (0 to 1)
uniform vec4 blur;            // amount, round (0 band, 1 circle), focus size, 0
uniform vec2 focus;           // the sharp point, in picture units
uniform vec4 light;           // shade lift, light strength, wash amount, glow
uniform vec3 light_colour;    // the light's colour, white for the game's
uniform vec2 light_dir;       // the wash's direction across the picture (a unit vector)
uniform vec4 bars;            // left, right, bottom, top: share of the picture covered
uniform float seed;           // the grain's pattern
uniform vec3 panorama;        // amount, half the field across (radians), its flat lens's tangent

out vec4 out_colour;

const float kGoldenAngle = 2.39996323;
const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);

float luma(vec3 c) {
    return dot(c, kLuma);
}

vec3 to_linear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 to_display(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

vec3 rgb_to_hsv(vec3 c) {
    vec4 k = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 p = mix(vec4(c.bg, k.wz), vec4(c.gb, k.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-6)), d / (q.x + 1e-6), q.x);
}

vec3 hsv_to_rgb(vec3 c) {
    vec3 p = abs(fract(c.xxx + vec3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

// How near `hue` is to `centre`, round the colour wheel: 1 on it, 0 past `width`.
float hue_band(float hue, float centre, float width) {
    float d = abs(hue - centre);
    d = min(d, 1.0 - d);
    return 1.0 - smoothstep(width * 0.4, width, d);
}

// A film's S curve on one channel: `k` above 0 more contrast, below 0 less.
vec3 s_curve(vec3 x, float k) {
    vec3 e = vec3(max(1.0 + k, 0.05));
    vec3 lo = 0.5 * pow(clamp(2.0 * x, 0.0, 1.0), e);
    vec3 hi = 1.0 - 0.5 * pow(clamp(2.0 - 2.0 * x, 0.0, 1.0), e);
    return mix(lo, hi, step(0.5, x));
}

// A smooth value noise, for grain that looks like film and not like single pixels.
float hash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

float noise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x),
        mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

// Where the picture's point `uv` is in the flat picture: the same place, or for a panorama where
// a cylinder's point falls on it (photo_projection.h, flat_point).
vec2 flat_point(vec2 uv) {
    vec2 p = uv * 2.0 - 1.0;
    float angle = p.x * panorama.y;
    vec2 bent = vec2(tan(angle), p.y * panorama.y / cos(angle)) / panorama.z;
    return mix(uv, bent * 0.5 + 0.5, panorama.x);
}

// The picture at `uv`, bent into a panorama when that is on. The sides of the flat picture are
// shrunk by it: three reads across the pixel keep them from flickering.
vec4 picture(vec2 uv) {
    if (panorama.x <= 0.0) {
        return textureLod(tex_T0, uv, 0.0);
    }
    vec2 third = vec2(texel.x / 3.0, 0.0);
    return (textureLod(tex_T0, flat_point(uv - third), 0.0) + textureLod(tex_T0, flat_point(uv), 0.0)
            + textureLod(tex_T0, flat_point(uv + third), 0.0)) / 3.0;
}

// How far the point is from the sharp area: 0 sharp, 1 fully blurred.
float defocus(vec2 uv) {
    float size = max(blur.z, 0.02);
    float band = clamp((abs(uv.y - focus.y) - blur.z) / size, 0.0, 1.0);
    vec2 d = (uv - focus) * vec2(aspect, 1.0);
    float round_ = clamp((length(d) - blur.z) / size, 0.0, 1.0);
    float t = mix(band, round_, blur.y);
    return t * t * (3.0 - 2.0 * t);
}

// The picture at `uv` through the lens: spread over a disk when out of focus, colours split at
// the edges by the aberration. Linear light.
vec3 lens(vec2 uv) {
    vec2 centre = uv - 0.5;
    float split = finish.w * 0.008 * dot(centre, centre) * 4.0;
    float radius = blur.x * 0.022 * defocus(uv);
    // In focus: one read, with the colours split.
    if (radius <= 0.0004) {
        return to_linear(vec3(
            picture(uv + centre * split).r,
            picture(uv).g,
            picture(uv - centre * split).b
        ));
    }
    // Out of focus: 32 reads on a golden-angle spiral, bright ones weighed more (bokeh).
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int i = 0; i < 32; ++i) {
        float r = sqrt((float(i) + 0.5) / 32.0) * radius;
        float a = float(i) * kGoldenAngle;
        vec2 o = vec2(cos(a), sin(a)) * r * vec2(1.0 / aspect, 1.0);
        vec3 c = to_linear(vec3(
            picture(uv + o + centre * split).r,
            picture(uv + o).g,
            picture(uv + o - centre * split).b
        ));
        float w = 1.0 + 6.0 * smoothstep(0.5, 1.0, luma(c));
        sum += c * w;
        weights += w;
    }
    return sum / weights;
}

void main() {
    vec2 uv = v_uv;
    vec3 c = lens(uv);

    // Sharpen: the picture less a little of its neighbours, where the lens is sharp.
    if (finish.z > 0.0) {
        vec3 around = to_linear(picture(uv + vec2(texel.x, 0.0)).rgb)
                      + to_linear(picture(uv - vec2(texel.x, 0.0)).rgb)
                      + to_linear(picture(uv + vec2(0.0, texel.y)).rgb)
                      + to_linear(picture(uv - vec2(0.0, texel.y)).rgb);
        float sharp = finish.z * 1.2 * (1.0 - blur.x * defocus(uv));
        c = max(c + (c - around * 0.25) * sharp, vec3(0.0));
    }

    // The light round bright parts: glow (the Light tab), halation (red light bleeding round
    // highlights, as film without its backing layer) and diffusion (a soft mist filter).
    if (light.w + film.x + film.y > 0.0) {
        vec3 near = vec3(0.0);
        vec3 wide = vec3(0.0);
        vec3 soft = vec3(0.0);
        for (int i = 0; i < 16; ++i) {
            float a = float(i) * kGoldenAngle;
            vec2 dir = vec2(cos(a), sin(a)) * vec2(1.0 / aspect, 1.0);
            float r = sqrt((float(i) + 0.5) / 16.0);
            vec3 s1 = to_linear(picture(uv + dir * r * 0.012).rgb);
            vec3 s2 = to_linear(picture(uv + dir * r * 0.035).rgb);
            near += max(s1 - 0.45, vec3(0.0));
            wide += max(s2 - 0.35, vec3(0.0));
            soft += s2;
        }
        near /= 16.0;
        wide /= 16.0;
        soft /= 16.0;
        c += near * light.w * 3.0;
        c += luma(wide + near) * halation_colour.rgb * film.x * 2.5;
        c = mix(c, max(c, soft), film.y * 0.45) + wide * film.y * 1.5;
    }

    // Exposure and white balance (temperature: blue to orange; tint: green to magenta).
    c *= tone.x;
    c *= vec3(1.0 + colour.y * 0.25, 1.0, 1.0 - colour.y * 0.25);
    c *= vec3(1.0 + colour.z * 0.1, 1.0 - colour.z * 0.12, 1.0 + colour.z * 0.1);

    // The scene light: its strength on the bright tones, the shade lift on the dark ones, its
    // colour over the bright ones, and the wash from one side.
    float l = luma(c);
    c *= 1.0 + light.y * smoothstep(0.05, 0.6, l);
    c += light.x * 0.06 * (1.0 - smoothstep(0.0, 0.2, l)) * (c + 0.15);
    c = mix(c, c * light_colour, smoothstep(0.02, 0.5, l));
    float side = dot(uv - 0.5, light_dir) + 0.5;
    c += light_colour * light.z * smoothstep(0.25, 1.1, side) * (0.04 + c * 0.6);

    // The filter's channel mix, in linear light as a film's dyes mix.
    c = max(vec3(dot(grade_r, c), dot(grade_g, c), dot(grade_b, c)), vec3(0.0));

    // To display values; the shoulder rolls the brightest parts off gently instead of clipping.
    vec3 p = to_display(c);
    float knee = 1.0 - grade_curve.y * 0.35;
    vec3 over = max(p - knee, vec3(0.0));
    p = min(p, vec3(knee)) + over / (1.0 + over / max(1.0 - knee, 1e-3));

    // The film curve: the filter's contrast and the player's, each an S round the middle.
    p = s_curve(clamp(p, 0.0, 1.0), grade_curve.x + tone.y * 0.8);

    // Highlights and shadows.
    l = luma(p);
    p += p * tone.z * 0.5 * smoothstep(0.45, 1.0, l);
    p += tone.w * 0.25 * (1.0 - smoothstep(0.0, 0.55, l)) * (1.0 - p * 0.5);

    // Lift (a colour in the blacks), gain (a colour on the whites).
    p = grade_lift + p * (1.0 - grade_lift);
    p *= mix(vec3(1.0), grade_gain, smoothstep(0.2, 1.0, p));

    // Split toning: one colour into the shadows, another into the highlights.
    l = luma(p);
    p += shadow_tint * (1.0 - smoothstep(0.0, 0.6, l)) + high_tint * smoothstep(0.35, 1.0, l);

    // Hue bands: greens, blues and oranges each turned and made stronger or softer.
    p = clamp(p, 0.0, 1.0);
    if (dot(abs(hue_bands), vec4(1.0)) + abs(hue_warm.x) + abs(hue_warm.y) > 0.0) {
        vec3 hsv = rgb_to_hsv(p);
        float weight = smoothstep(0.05, 0.25, hsv.y);
        float g = hue_band(hsv.x, 0.30, 0.12) * weight;
        float b = hue_band(hsv.x, 0.60, 0.10) * weight;
        float o = hue_band(hsv.x, 0.07, 0.07) * weight;
        hsv.x = fract(hsv.x + g * hue_bands.x + b * hue_bands.z + o * hue_warm.x);
        hsv.y = clamp(hsv.y * (1.0 + g * hue_bands.y + b * hue_bands.w + o * hue_warm.y), 0.0, 1.0);
        p = hsv_to_rgb(hsv);
    }

    // Saturation (the filter's factor and the player's), then vibrance: the dull colours raised
    // more than the strong ones.
    l = luma(p);
    float strong = max(max(p.r, p.g), p.b) - min(min(p.r, p.g), p.b);
    float sat = grade_curve.z * (1.0 + colour.x) * (1.0 + grade_curve.w * (1.0 - strong));
    p = mix(vec3(l), p, sat);

    // Black and white with the filter's channel weights, then toned (sepia, selenium); the
    // whites stay white.
    float m = clamp(dot(p, mono.yzw), 0.0, 1.0);
    vec3 toned = mix(m * mono_tone.rgb, vec3(m), m * m);
    p = mix(p, toned, mono.x);

    // A comic's print: few tones, outlines in ink, and dots in the dark parts.
    if (mono_tone.a > 0.0) {
        vec3 steps = floor(clamp(p, 0.0, 1.0) * 5.0 + 0.5) / 5.0;
        p = mix(p, mix(p, steps, 0.75), mono_tone.a);
    }
    if (film.w > 0.0) {
        float tl = luma(picture(uv + vec2(-texel.x, texel.y)).rgb);
        float tr = luma(picture(uv + vec2(texel.x, texel.y)).rgb);
        float bl = luma(picture(uv + vec2(-texel.x, -texel.y)).rgb);
        float br = luma(picture(uv + vec2(texel.x, -texel.y)).rgb);
        float gx = (tr + br) - (tl + bl);
        float gy = (tl + tr) - (bl + br);
        float edge = smoothstep(0.12, 0.35, sqrt(gx * gx + gy * gy));
        p *= 1.0 - edge * film.w * 0.85;
    }
    if (film.z > 0.0) {
        float cell = 5.0 * max(scale, 0.5);
        vec2 q = mat2(0.7071, -0.7071, 0.7071, 0.7071) * gl_FragCoord.xy / cell;
        float d = length(fract(q) - 0.5);
        float r = sqrt(clamp(1.0 - luma(p), 0.0, 1.0)) * 0.62;
        float dot_ = 1.0 - smoothstep(r - 0.06, r + 0.06, d);
        p *= 1.0 - dot_ * film.z * 0.45;
    }

    // Colour pop: the picked hue kept, the rest grey.
    if (isolate.y > 0.0) {
        vec3 hsv = rgb_to_hsv(clamp(p, 0.0, 1.0));
        float keep = hue_band(hsv.x, isolate.x, 0.09) * smoothstep(0.12, 0.3, hsv.y);
        p = mix(p, mix(vec3(luma(p)), p, keep), isolate.y);
    }

    // Vignette: the corners fall off as a lens's do.
    vec2 v = (uv - 0.5) * vec2(aspect, 1.0) / max(aspect, 1.0);
    float falloff = smoothstep(0.2, 0.85, length(v) * 1.15);
    p *= 1.0 - finish.x * falloff * (0.75 + 0.25 * falloff);

    // Grain: two sizes of smooth noise, strongest in the middle tones as film's is, a touch of
    // colour in it. The pattern stays put, so a still picture stays still.
    vec2 g = gl_FragCoord.xy / (max(scale, 0.5) * max(halation_colour.a, 0.5)) + seed * 17.0;
    float n = (noise(g * 1.1) - 0.5) * 0.65 + (noise(g * 2.3 + 31.0) - 0.5) * 0.35;
    vec3 tint = vec3(noise(g + 5.0), noise(g + 9.0), noise(g + 13.0)) - 0.5;
    l = luma(p);
    float amount = finish.y * 0.22 * (0.35 + 0.65 * (1.0 - abs(l - 0.45) * 1.6));
    p += (n + tint * 0.15) * amount;

    p = clamp(p, 0.0, 1.0);

    // The crop's bars.
    if (uv.x < bars.x || uv.x > 1.0 - bars.y || uv.y < bars.z || uv.y > 1.0 - bars.w) {
        p = vec3(0.0);
    }
    out_colour = vec4(p, 1.0);
}
)glsl";
}  // namespace openrac::shader_sources::renderer_ui_photo_look
