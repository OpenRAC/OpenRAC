// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef OPENRAC_EARLY_UPSCALE_COMPUTE
// openrac_mode: early_lighting_enabled
uniform int early_lighting_enabled;
#ifndef OPENRAC_EARLY_TRANSLUCENT
// openrac_mode: early_upscale_enabled
uniform int early_upscale_enabled;
layout(std430, binding = 12) readonly buffer EarlyResolved {
    uvec2 early_resolved[];
};
#endif
#endif
// openrac_mode: early_scale
uniform int early_scale;  // Pixels a side of one cache cell: 2, or 4 (early-lighting-quarter).
uniform samplerBuffer early_values;
uniform usamplerBuffer early_guides;
uniform mat4 early_projection;
uniform vec2 early_extent;
#ifdef OPENRAC_CLOUD_SHADOWS
uniform int early_cloud_guides;
#endif

#ifndef OPENRAC_EARLY_UPSCALE_COMPUTE
uniform vec2 gameplay_rim_parameters;  // Strength and edge falloff.
uniform vec2 gameplay_rim_lift;  // Luminance exponent (one disables lift) and maximum gain.

// A bounded artistic edge light using the reconstructed GI, with no extra probe lookup.
vec3 gameplay_rim(vec3 indirect, vec3 normal_view, vec3 toward_camera) {
    float facing = clamp(dot(normal_view, normalize(toward_camera)), 0.0, 1.0);
    float edge = 1.0 - facing;
    vec3 diffuse = max(indirect, vec3(0.0)) / 3.14159265359;
    if (gameplay_rim_lift.x < 1.0) {
        // Apply one RGB gain in linear space: preserve hue, keep black black and bound near-zero GI.
        // Lift only below 18% grey; brighter surroundings retain their existing contribution.
        float luminance = dot(diffuse, vec3(0.2126, 0.7152, 0.0722));
        float gain = pow(max(luminance / 0.18, 1e-6), gameplay_rim_lift.x - 1.0);
        diffuse *= clamp(gain, 1.0, gameplay_rim_lift.y);
    }
    float peak = max(max(diffuse.r, diffuse.g), diffuse.b);
#ifdef OPENRAC_USE_FP16
    // Normalize HDR diffuse before narrowing; the edge response and resulting colour are bounded.
    mp_vec3 colour = mp_vec3(diffuse / (1.0 + peak));
    mp_float response = mp_float(gameplay_rim_parameters.x)
        * pow(mp_float(edge), mp_float(gameplay_rim_parameters.y));
    return vec3(response * colour);
#else
    return gameplay_rim_parameters.x * pow(edge, gameplay_rim_parameters.y) * diffuse
           / (1.0 + peak);
#endif
}

#endif

vec3 early_decode_normal(uint bits) {
    vec2 xy = vec2(bits & 255u, (bits >> 8u) & 255u) / 255.0 * 2.0 - 1.0;
    vec3 n = vec3(xy, 1.0 - abs(xy.x) - abs(xy.y));
    float t = clamp(-n.z, 0.0, 1.0);
    n.xy += mix(vec2(t), vec2(-t), greaterThanEqual(n.xy, vec2(0)));
    return normalize(n);
}

// All four cache cells carry light. Weight their depth and normal agreement without
// excluding cells, and use the same weights for irradiance and each shadow channel.
void early_reconstruct(
    vec2 fragment_position,
    vec3 eye_position,
    vec3 normal_view,
    out vec4 result,
    out float hero_visibility,
    out float cloudy_sun,
    out float fill_visibility
) {
    ivec2 half_extent = (ivec2(early_extent) + early_scale - 1) / early_scale;
    vec2 coordinate = fragment_position / float(early_scale) - 0.5;
    ivec2 begin = ivec2(floor(coordinate));
    vec2 fraction = fract(coordinate);
    // Two passes keep only the four scores live: the second fetches again what it weights,
    // instead of holding four samples in registers (fewer registers, more pixels in flight).
    float scores[4];
    float best = 1e30;
    float footprint =
        max(-eye_position.z, 0.0) * float(early_scale) / (abs(early_projection[1][1]) * early_extent.y);
    // The GL-compatible vertex projection and D24 depth both contribute
    // reconstruction error. Compare candidates relatively, not to a hard cutoff.
    float tolerance = 0.002 + max(-eye_position.z, 0.0) * 0.0002 + footprint * 0.1;
    for (int i = 0; i < 4; ++i) {
        int x = i & 1, y = i >> 1;
        ivec2 cell = clamp(begin + ivec2(x, y), ivec2(0), half_extent - 1);
        int index = cell.y * half_extent.x + cell.x;
        uint bits = texelFetch(early_guides, index * 2 + 1).r;
        scores[i] = 1e30;
        if ((bits & (1u << 19u)) == 0u) {
            continue;
        }
        vec3 n = early_decode_normal(bits);
        uint selected = ((bits >> 16u) & 3u) | (((bits >> 28u) & 3u) << 2u);
        ivec2 pixel = cell * early_scale
                      + ivec2(selected % uint(early_scale), selected / uint(early_scale));
        float depth = uintBitsToFloat(texelFetch(early_guides, index * 2).r);
        float distance = early_projection[3][2] / (depth * 2.0 + (early_projection[2][2] - 1.0));
        vec2 ndc = (vec2(pixel) + 0.5) / early_extent * 2.0 - 1.0;
        vec3 p = vec3(
                     (ndc + early_projection[2].xy)
                         / vec2(early_projection[0][0], early_projection[1][1]),
                     -1.0
                 )
                 * distance;
        vec3 delta = p - eye_position;
        float plane_error =
            max(abs(dot(delta, normal_view)), abs(dot(delta, n)) - length(delta) * 0.02);
        scores[i] = plane_error / tolerance + 8.0 * (1.0 - clamp(dot(n, normal_view), -1.0, 1.0));
        best = min(best, scores[i]);
    }
    result = vec4(0);
    hero_visibility = 0.0;
    cloudy_sun = 0.0;
    fill_visibility = 0.0;
    float total = 0.0;
    for (int i = 0; i < 4; ++i) {
        int x = i & 1, y = i >> 1;
        ivec2 cell = clamp(begin + ivec2(x, y), ivec2(0), half_extent - 1);
        int index = cell.y * half_extent.x + cell.x;
        float spatial =
            max(0.001,
                (x == 0 ? 1.0 - fraction.x : fraction.x) * (y == 0 ? 1.0 - fraction.y : fraction.y)
            );
        float difference = min(32.0, max(0.0, scores[i] - best) * 8.0);
        float squared = difference * difference;
        float weight = spatial / (1.0 + squared * squared);
        vec4 sample_value = texelFetch(early_values, index);
        sample_value.rgb = (exp2(sample_value.rgb * 20.0) - 1.0) / 16.0;
        uint bits = texelFetch(early_guides, index * 2 + 1).r;
        result += sample_value * weight;
        hero_visibility += float((bits >> 20u) & 255u) / 255.0 * weight;
        bool use_cloud = false;
#ifdef OPENRAC_CLOUD_SHADOWS
        use_cloud = early_cloud_guides != 0 && cloud_shadow_shape.w > 0.0;
#endif
        if (use_cloud || fill_shadow_count > 0) {
            int extra_index = half_extent.x * half_extent.y * 2 + index;
            uint extra = texelFetch(early_guides, extra_index).r;
            cloudy_sun += (use_cloud ? float(extra & 255u) / 255.0 : sample_value.a) * weight;
            fill_visibility += float((extra >> 8u) & 255u) / 255.0 * weight;
        } else {
            cloudy_sun += sample_value.a * weight;
            fill_visibility += weight;
        }
        total += weight;
    }
    result /= total;
    hero_visibility /= total;
    cloudy_sun /= total;
    fill_visibility /= total;
}

#ifndef OPENRAC_EARLY_UPSCALE_COMPUTE
bool early_surface(
    vec3 eye_position,
    vec3 normal_view,
    out vec4 result,
    out float hero_visibility,
    out float cloudy_sun,
    out float fill_visibility
) {
    result = vec4(0, 0, 0, 1);
    hero_visibility = 1.0;
    cloudy_sun = 1.0;
    fill_visibility = 1.0;
#ifdef OPENRAC_EARLY_TRANSLUCENT
    // A blended fringe reads the lighting of the cached surface nearest its own (blended-early-light):
    // a hard cutoff to the original lighting showed as 4x4 bright blocks.
    if (early_lighting_enabled == 0 || effect_pass != 0) {
        return false;
    }
#else
    if (early_lighting_enabled == 0 || translucent_pass != 0 || effect_pass != 0) {
        return false;
    }
#endif
#ifndef OPENRAC_EARLY_TRANSLUCENT
    if (early_upscale_enabled != 0) {
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        uvec2 words = early_resolved[pixel.y * int(early_extent.x) + pixel.x];
        if ((words.x & 0x80000000u) != 0u) {
            vec3 encoded = vec3(words.x & 1023u, (words.x >> 10u) & 1023u,
                                (words.x >> 20u) & 1023u) / 1023.0;
            vec4 shadows = unpackUnorm4x8(words.y);
            result = vec4((exp2(encoded * 20.0) - 1.0) / 16.0, shadows.x);
            hero_visibility = shadows.y;
            cloudy_sun = shadows.z;
            fill_visibility = shadows.w;
            return true;
        }
    }
#endif
    early_reconstruct(gl_FragCoord.xy, eye_position, normal_view, result, hero_visibility,
                      cloudy_sun, fill_visibility);
    return true;
}
#endif
