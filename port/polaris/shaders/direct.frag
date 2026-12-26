#version 410 core
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The chip's texture function, fog and alpha test, per pixel, in the chip's
// units (colour bytes 0..255, 0x80 = 1.0 when modulating; alpha 0x80 opaque).
// Blending and the depth test are GL's fixed-function state.

in vec3 v_stq;
in vec4 v_colour;
in float v_colour_w;
in float v_fog;
#ifdef OPENRAC_EFFECT_MATERIAL
#define OPENRAC_EFFECT_WORLD 1
in vec3 v_world;
#endif

#ifdef OPENRAC_EFFECT_LAYERS
in vec2 v_mask_st;
in float v_mask_alpha;
uniform int layer_step;       // which draw of the blend: 0 Cs Ad, 1 to 3 the parts of (Cd - Cs) Ad + Cd
#endif

uniform sampler2D tex_T0;
#ifdef OPENRAC_EFFECT_PAIR
// Effect quads that take turns with two textures are one draw: v_pair picks the second one.
flat in float v_pair;
uniform sampler2D tex_T2;
#endif
#ifndef OPENRAC_EFFECT_FIXED
uniform sampler2D tex_T1;      // with distance_field: R the glyphs' opacity, A the distance to their edge
#endif
uniform int textured;
uniform int tcc;              // take alpha from the texture
uniform int tfx;              // 0 modulate, 1 decal, 2 highlight, 3 highlight2
uniform float tex_alpha_scale;  // 1: texture alpha in the chip's units; 0.5: 0..255
uniform int fog_enable;       // 0 off, 1 by v_fog, 2 by v_fog / v_colour_w (effect.vert)
uniform vec3 fog_colour;      // 0..255
uniform int alpha_test;       // 0 off, else TEST.ATST (2 LESS ... 7 NOTEQUAL)
uniform float alpha_ref;      // TEST.AREF
uniform int alpha_keep_failing;  // the second pass of the double draw
uniform int distance_field;   // the texture's alpha is a distance field (text drawn sharp)
uniform int sharp_scale;      // a picture scaled up: cubic (Catmull-Rom) instead of bilinear
uniform int area_filter;      // a pack's picture: the mip levels it has, 0 for any other texture
uniform int area_by_alpha;    // with area_filter: a texel's colour counts as much as the texel shows
uniform int sharpen_alpha;    // a pack's font drawn larger than it is: 1 the shadow's edge, 2 the text's
uniform int source_scale;     // the blend's weight of Cs, applied here (GlBlend): 1 As, 2 FIX; 3, 4 the weight itself; 5 As, cut
uniform float source_fix;     // FIX / 128, unclamped

layout(location = 0) out vec4 out_colour;

#ifndef OPENRAC_EFFECT_FIXED
bool alpha_passes(float a) {
    float value = floor(a + 0.5);
    switch (alpha_test) {
        case 2: return value < alpha_ref;
        case 3: return value <= alpha_ref;
        case 4: return value == alpha_ref;
        case 5: return value >= alpha_ref;
        case 6: return value > alpha_ref;
        case 7: return value != alpha_ref;
        default: return true;
    }
}

#endif

#ifdef OPENRAC_UPSCALED_TEXTURE_COLOURS
// OPENRAC_UPSCALED_TEXTURE_COLOURS_SOURCE
#endif

// A picture drawn larger than it is: Catmull-Rom through five bilinear taps, which keeps edges and
// small text crisp where bilinear blurs them. Where it is not larger (a texel is at least a pixel),
// the plain sample.
vec4 sample_scaled_picture(vec2 uv) {
    vec2 size = vec2(textureSize(tex_T0, 0));
    vec2 texel = uv * size;
    if (max(length(dFdx(texel)), length(dFdy(texel))) >= 1.0) {
        return texture(tex_T0, uv);
    }
    vec2 centre = floor(texel - 0.5) + 0.5;
    vec2 f = texel - centre;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 near = (centre + w2 / w12) / size;
    vec2 before = (centre - 1.0) / size;
    vec2 after = (centre + 2.0) / size;
    vec4 sum = texture(tex_T0, vec2(near.x, before.y)) * (w12.x * w0.y)
             + texture(tex_T0, vec2(before.x, near.y)) * (w0.x * w12.y)
             + texture(tex_T0, near) * (w12.x * w12.y)
             + texture(tex_T0, vec2(after.x, near.y)) * (w3.x * w12.y)
             + texture(tex_T0, vec2(near.x, after.y)) * (w12.x * w3.y);
    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return clamp(sum / weight, 0.0, 1.0);
}

#ifndef OPENRAC_EFFECT_FIXED
// Three bilinear taps that weigh every texel from `centre - width / 2` to `centre + width / 2` by
// how much of it lies inside (`width` 1 to 4, so six texels at most): their places, in texels.
vec3 area_taps(float centre, float width, out vec3 weights) {
    float low = centre - 0.5 * width;
    float high = centre + 0.5 * width;
    float first = floor(low);
    vec3 even = first + vec3(0.0, 2.0, 4.0);
    vec3 a = clamp(min(vec3(high), even + 1.0) - max(vec3(low), even), 0.0, 1.0);
    vec3 b = clamp(min(vec3(high), even + 2.0) - max(vec3(low), even + 1.0), 0.0, 1.0);
    weights = (a + b) / width;
    return even + 0.5 + b / max(a + b, vec3(1e-6));
}

// The texels a screen pixel spans across and down, at the texture's own size.
vec2 texels_a_pixel(vec2 uv) {
    vec2 size = vec2(textureSize(tex_T0, 0));
    vec2 dx = dFdx(uv) * size;
    vec2 dy = dFdy(uv) * size;
    return sqrt(dx * dx + dy * dy);
}

// A picture drawn smaller than it is (`width` texels a pixel): the mean of the texels under the
// screen pixel, as if the picture had been drawn at this size. Mip levels alone blur it and
// bilinear alone skips texels.
vec4 sample_area(vec2 uv, vec2 width) {
    // Past four texels a pixel, the mip level that brings it to four or fewer, if it has one.
    float level = ceil(log2(max(max(width.x, width.y), 1e-6) / 4.0) - 1e-3);
    level = clamp(level, 0.0, float(area_filter - 1));
    vec2 size = vec2(textureSize(tex_T0, int(level)));
    width = clamp(width / exp2(level), 1.0, 4.0);
    vec3 weights_x;
    vec3 weights_y;
    vec3 x = area_taps(uv.x * size.x, width.x, weights_x) / size.x;
    vec3 y = area_taps(uv.y * size.y, width.y, weights_y) / size.y;
    vec4 plain = vec4(0.0);
    vec3 drawn = vec3(0.0);
    // Up to three texels a pixel lie inside the first two taps.
    int taps_x = width.x > 3.0 ? 3 : 2;
    int taps_y = width.y > 3.0 ? 3 : 2;
    for (int j = 0; j < taps_y; ++j) {
        for (int i = 0; i < taps_x; ++i) {
            vec4 t = textureLod(tex_T0, vec2(x[i], y[j]), level);
            float weight = weights_x[i] * weights_y[j];
            plain += t * weight;
            drawn += t.rgb * (t.a * weight);
        }
    }
    return area_by_alpha != 0 && plain.a > 0.0 ? vec4(drawn / plain.a, plain.a) : plain;
}

// The alpha `a` (1 is opaque) of a pack's font drawn larger than it is, with its edge a screen
// pixel wide: the soft edge let the shadow behind the text show as black strokes over the letters.
float sharpen_glyph(vec2 uv, float a) {
    // The glyph's own opacity here: the most of this pixel and its four neighbours. A pack may
    // fade its glyphs to see-through; the edge is found against that opacity, so none is cut off.
    vec2 dx = dFdx(uv);
    vec2 dy = dFdy(uv);
    float to_units = 255.0 * tex_alpha_scale / 128.0;
    float fill = max(max(a, texture(tex_T0, uv + dx).a * to_units),
                     max(texture(tex_T0, uv - dx).a * to_units,
                         max(texture(tex_T0, uv + dy).a * to_units,
                             texture(tex_T0, uv - dy).a * to_units)));
    fill = clamp(fill, 1e-3, 1.0);
    float n = clamp(a / fill, 0.0, 1.0);
    float w = max(fwidth(n) * 0.75, 1e-4);
    // The text grows a little over its shadow.
    float edge = sharpen_alpha == 2 ? 0.44 : 0.5;
    return smoothstep(edge - w, edge + w, n) * fill;
}
#endif

#ifdef OPENRAC_EFFECT_LAYERS
// What the draw `layer_step` blends in for the colour `cs`, weighed by the alpha Ad the mask strip
// would have written: up to 0xFF, twice what the frame's alpha can hold.
vec3 layer_colour(vec3 cs) {
    float texel = sample_upscaled_texture_colours(v_mask_st).a * 255.0 * tex_alpha_scale;
    float vertex = v_mask_alpha / v_colour_w;
    float ad = min(floor(floor(vertex + 0.01) * floor(texel + 0.05) / 128.0), 255.0);
    float weight = ad / 128.0;
    cs = floor(cs + 0.01);
    if (layer_step == 0) {
        return min(floor(cs * weight + 0.001), 255.0);
    }
    // (Cd - Cs) Ad + Cd is (Cd - Cs Ad / (1 + Ad)) (1 + Ad). Subtracting first and scaling after
    // clamps at 0 and 255 only where the chip does. The half stands for the chip's cut to a
    // whole number.
    if (layer_step == 1) {
        return ad > 0.0 ? (cs * weight + 0.5) / (1.0 + weight) : vec3(0.0);
    }
    // One draw scales by 2 at most: 1 + Ad is the product of two.
    float first = min(weight, 1.0);
    return vec3(255.0 * (layer_step == 2 ? first : (1.0 + weight) / (1.0 + first) - 1.0));
}
#endif

void main() {
    vec4 c = v_colour / v_colour_w;
    float fog = fog_enable == 2 ? clamp(v_fog / v_colour_w, 0.0, 1.0) : v_fog;
    // Active volumetric transport replaces the strip's authored fog.
    bool apply_fog = fog_enable != 0;
#ifdef OPENRAC_EFFECT_ATMOSPHERE
    apply_fog = apply_fog && atmosphere_enabled == 0;
#endif
#ifdef OPENRAC_EFFECT_FOG
    bool gs_colour = apply_fog && textured != 0 && tfx == 0;
#endif
#ifndef OPENRAC_EFFECT_FIXED
    if (textured != 0)
#endif
    {
        // S/Q, T/Q per pixel, as the chip divides.
#if defined(OPENRAC_EFFECT_PAIR)
        // v_pair is flat, the same over a whole triangle, so the derivatives stay valid.
        vec4 t = (v_pair > 0.5 ? texture(tex_T2, v_stq.xy / v_stq.z)
                               : sample_upscaled_texture_colours(v_stq.xy / v_stq.z))
                 * 255.0;
#elif defined(OPENRAC_UPSCALED_TEXTURE_COLOURS)
        vec4 t = sample_upscaled_texture_colours(v_stq.xy / v_stq.z) * 255.0;
#else
        vec4 t = (sharp_scale != 0 ? sample_scaled_picture(v_stq.xy / v_stq.z)
                                   : texture(tex_T0, v_stq.xy / v_stq.z))
                 * 255.0;
#ifndef OPENRAC_EFFECT_FIXED
        vec2 width = area_filter != 0 ? texels_a_pixel(v_stq.xy / v_stq.z) : vec2(0.0);
        // Drawn at its size or larger, a pack's picture keeps the plain sample. That one is taken
        // for every pixel: its derivatives need the neighbours to take it too.
        bool smaller = max(width.x, width.y) > 1.0;
        if (smaller) {
            t = sample_area(v_stq.xy / v_stq.z, width) * 255.0;
        }
#endif
#endif
#ifndef OPENRAC_EFFECT_FIXED
        if (distance_field != 0) {
            // The edge from the distance field, about a pixel wide at any size; inside it, the
            // glyph's own opacity (the font fades its glyphs downwards), in the chip's units.
            vec4 f = texture(tex_T1, v_stq.xy / v_stq.z);
            float w = max(fwidth(f.a) * 0.75, 1e-4);
            t.a = smoothstep(0.5 - w, 0.5 + w, f.a) * f.r * 128.0;
        } else
#endif
        {
            t.a *= tex_alpha_scale;
        }
#if !defined(OPENRAC_EFFECT_FIXED) && !defined(OPENRAC_EFFECT_PAIR) \
    && !defined(OPENRAC_UPSCALED_TEXTURE_COLOURS)
        if (sharpen_alpha != 0) {
            // Worked out for every pixel, as its derivatives need the neighbours' too.
            float sharpened = sharpen_glyph(v_stq.xy / v_stq.z, t.a / 128.0) * 128.0;
            t.a = smaller ? t.a : sharpened;
        }
#endif
        // Byte RGB products are bounded by 255*255=65025 (<65504); alpha remains FP32.
        if (tfx == 0) {
#ifdef OPENRAC_EFFECT_FOG
            if (gs_colour) {
                // Keep the GS's byte truncation between sampling, modulation and fog.
                // Allow a small tolerance for sampler precision at integer texel values.
                c.rgb = trunc(trunc(c.rgb) * trunc(t.rgb + 0.05) / 128.0);
            } else
#endif
            {
                c.rgb = vec3(mp_vec3(c.rgb) * mp_vec3(t.rgb) / mp_float(128));
            }
            // The chip's alpha is whole: (Av * At) >> 7. Faint smoke and glows came out about 1.8x
            // too bright without the cut.
            c.a = tcc != 0 ? floor(floor(c.a + 0.01) * floor(t.a + 0.05) / 128.0) : c.a;
        } else if (tfx == 1) {
            c.rgb = t.rgb;
            c.a = tcc != 0 ? t.a : c.a;
        } else if (tfx == 2) {
            c.rgb = vec3(mp_vec3(c.rgb) * mp_vec3(t.rgb) / mp_float(128) + mp_float(c.a));
            c.a = tcc != 0 ? c.a + t.a : c.a;
        } else {
            c.rgb = vec3(mp_vec3(c.rgb) * mp_vec3(t.rgb) / mp_float(128) + mp_float(c.a));
            c.a = tcc != 0 ? t.a : c.a;
        }
    }
    // COLCLAMP: the chip clamps to 0..255.
    c = clamp(c, 0.0, 255.0);
    if (apply_fog) {
#ifdef OPENRAC_EFFECT_FOG
        if (gs_colour) {
            // It normalises the byte to 255, while the GS uses a divisor of 256.
            c.rgb = trunc(mix(fog_colour, c.rgb, fog * (255.0 / 256.0)));
        } else
#endif
        {
            c.rgb = vec3(mix(mp_vec3(fog_colour), mp_vec3(c.rgb), mp_float(fog)));
        }
    }
#ifndef OPENRAC_EFFECT_FIXED
    // A pixel that fails the test writes nothing.
    bool failed = alpha_test != 0 && alpha_passes(c.a) == (alpha_keep_failing != 0);
#ifdef OPENRAC_SAMPLE_MASK
    // On a multisampled frame its samples are masked out: with discard there, Intel Arc's driver
    // lost whole draws (menu text).
    gl_SampleMask[0] = failed ? 0 : -1;
#else
    // Elsewhere it is discarded and gl_SampleMask is never written: on one sample a pixel, Adreno
    // drew a flickering checkerboard over the menus' panels when it was.
    if (failed) {
        discard;
    }
#endif
#endif
    // Alpha 0x80 is 1.0 for blending.
#ifdef OPENRAC_EFFECT_MATERIAL
    c.rgb = effect_material(c.rgb / 255.0) * 255.0;
#endif
#ifdef OPENRAC_EFFECT_COMPOSITE
    if (effect_has_composite()) {
        vec3 medium_transmittance = vec3(1), medium_scatter = vec3(0);
#ifdef OPENRAC_EFFECT_ATMOSPHERE
        medium_transmittance = atmosphere_apply(vec3(1), v_world, false);
        medium_scatter = atmosphere_apply(vec3(0), v_world, atmosphere_inscatter != 0);
#endif
        out_colour = effect_composite(medium_transmittance, medium_scatter);
        return;
    }
#endif
#ifdef OPENRAC_EFFECT_ATMOSPHERE
    c.rgb = atmosphere_apply(c.rgb / 255.0, v_world, atmosphere_inscatter != 0) * 255.0;
#endif
#ifdef OPENRAC_EFFECT_LAYERS
    out_colour = vec4(layer_colour(c.rgb) / 255.0, c.a / 128.0);
    return;
#endif
    // Weights above 1 (As or FIX up to 0xFF) that GL's blend factors would clamp.
    // The chip cuts the weighted colour to a whole number too: (Cs * As) >> 7.
    if (source_scale == 1) {
        c.rgb = min(floor(c.rgb * floor(c.a + 0.01) / 128.0 + 0.001), 255.0);
    } else if (source_scale == 2) {
        c.rgb = min(floor(c.rgb * source_fix + 0.001), 255.0);
    } else if (source_scale == 3) {
        c.rgb = vec3(min(c.a / 128.0, 1.0) * 255.0);  // Cd (As + 1): As as the colour, DST_COLOR
    } else if (source_scale == 4) {
        c.rgb = vec3(min(source_fix, 1.0) * 255.0);  // Cd (FIX + 1)
    } else if (source_scale == 5) {
        // (Cs - Cd) As + Cd, GL adding Cd (1 - As): the chip cuts (Cs - Cd) As down to a whole
        // number, so Cs As goes in a hair under half a step low and GL's rounding cuts too.
        c.rgb = max(c.rgb * min(c.a, 128.0) / 128.0 - 0.498, 0.0);
    }
    out_colour = vec4(c.rgb / 255.0, c.a / 128.0);
}
