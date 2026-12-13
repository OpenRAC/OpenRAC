// SPDX-License-Identifier: GPL-3.0-or-later
// Shared fragment sampler; CPU reference: lighting/probes.cpp. All coordinates
// and distance moments are in game world units. Atlas stores E^(1/5), where E
// is full irradiance, not E/pi. Sampling returns linear E.
uniform sampler2D probe_irradiance;
uniform sampler2D probe_moments;
uniform sampler2D probe_spread;
uniform sampler2D probe_depth_ranges;
// Zero reads moments, one local ASTC, two linear RG8 and three curved RG16 UNORM.
// The switches every Vulkan pipeline fixes as constants (pipeline variants).
// openrac_mode: probe_depth_mode probe_retail_anchor probe_gpu_selection probe_mode probe_receiver
// openrac_mode: probe_backlight sun_shadow_separate_maps shadow_atlas_enabled sun_shadow_enabled
// openrac_mode: hero_shadow_enabled sun_shadow_fast
uniform int probe_depth_mode;
uniform sampler2D probe_metadata;
uniform vec3 probe_origin;
uniform vec3 probe_spacing;
uniform vec4 probe_frame;
uniform vec3 probe_dimensions;
uniform float probe_resolution;
uniform int probe_tiles_x;
uniform float probe_gi_multiplier;
uniform vec3 probe_sunlight_scale;
// XYZ is a world-space travel direction; W enables the primary-light override.
uniform vec4 probe_sunlight_direction;
uniform float probe_terrain_albedo;
// Going Commando's relit terrain uses directional and probe lighting.
uniform int probe_terrain_directional_only;
// Preserve the authored moby ambient floor and, where enabled, the original terrain baseline.
uniform int probe_retail_anchor;
uniform float probe_normal_bias;
uniform float probe_view_bias;
uniform vec3 probe_dense_origin[3];
uniform vec3 probe_dense_spacing[3];
uniform vec4 probe_dense_frame[3];
uniform vec3 probe_dense_dimensions[3];
uniform int probe_dense_offset[3];
uniform float probe_dense_weight[3];
uniform int probe_gpu_selection;
uniform int probe_region_count;
uniform vec2 probe_tile_extent;
uniform usamplerBuffer probe_region_masks;

layout(std140) uniform ProbeRegions {
    vec4 probe_regions[4096];
};

uniform int probe_mode;      // 0 original, 1 combined, 2 indirect, 3 direct, 4 coverage
uniform int probe_receiver;  // 0 unchanged, 1 terrain, 2 moby
uniform int probe_effect;    // additive effects stay unlit
uniform int probe_backlight;
uniform sampler2D hero_shadow_map;
uniform mat4 hero_shadow_matrix;
uniform int hero_shadow_enabled;
uniform int hero_shadow_airborne;
// Transition progress fades the platforming cue and delays rig self-shadowing until grounded.
uniform float hero_shadow_air_blend;
uniform vec3 hero_shadow_up_offset; // Local up relative to world up.
uniform int hero_shadow_receiver;
uniform sampler2D sun_shadow_map0;
uniform sampler2D sun_shadow_map1;
uniform sampler2D sun_shadow_map2;
uniform sampler2D sun_shadow_map3;
uniform mat4 sun_shadow_matrix[4];
uniform mat4 sun_shadow_view;
uniform vec4 sun_shadow_ends;
uniform float sun_shadow_near;
uniform int sun_shadow_enabled;
uniform int sun_shadow_count;
uniform int fill_shadow_count;
uniform vec4 fill_shadow_ends;
uniform float fill_shadow_near;
uniform int ship_fill_shadow_enabled;
uniform vec3 fill_shadow_direction;
uniform int sun_shadow_fast;
uniform int sun_shadow_separate_maps;
uniform int shadow_atlas_enabled;
uniform vec4 shadow_atlas_rects[5];
uniform vec4 light_sets[64];
uniform vec4 level_directional_lights[4]; // Main colour/direction, then fill colour/direction.
uniform vec4 probe_point_position[8];
uniform vec4 probe_point_colour[8];
// Default local lights retain the standalone shader's original eight-light interface.
#ifndef OPENRAC_FORWARD_PLUS
#define LOCAL_LIGHT_LOOP(i) for(int i=0;i<8;++i)
#define LOCAL_POSITION(i) probe_point_position[i]
#define LOCAL_COLOUR(i) probe_point_colour[i]
#define LOCAL_CONE(i,d) 1.
#define LOCAL_ATTENUATION(d,r) (1.0-(d)/(r))
#endif

vec2 probe_oct(vec3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 p = n.xy;
    if (n.z < 0.0) {
        p = (1.0 - abs(p.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(p, vec2(0.0)));
    }
    return p * 0.5 + 0.5;
}

vec2 probe_map_uv(ivec2 tile, vec3 direction) {
    vec2 pixel =
        vec2(tile) * (probe_resolution + 2.0) + 1.0 + probe_oct(direction) * probe_resolution;
    return pixel / vec2(textureSize(probe_irradiance, 0));
}


// Map seam taps to their interior copy before reading independently compressed blocks.
ivec2 probe_depth_wrap(ivec2 p) {
    bool x = p.x == 0 || p.x == 7;
    bool y = p.y == 0 || p.y == 7;
    if (x && y) return ivec2(p.x == 0 ? 6 : 1, p.y == 0 ? 6 : 1);
    if (x) return ivec2(p.x == 0 ? 1 : 6, 7 - p.y);
    if (y) return ivec2(7 - p.x, p.y == 0 ? 1 : 6);
    return p;
}

// Retain FP32: local mean differences and the total-variance identity avoid moment cancellation.
vec2 probe_depth_sample(ivec2 tile, vec3 direction, float receiver_distance, vec2 atlas_extent) {
    vec2 oct = probe_oct(direction);
    if (probe_depth_mode == 0) {
        // Raw maps share the irradiance atlas extent cached by receiver setup.
        vec2 pixel = vec2(tile) * (probe_resolution + 2.0) + 1.0 + oct * probe_resolution;
        vec2 m = texture(probe_moments, pixel / atlas_extent).rg;
        return vec2(m.x, max(0.0, m.y - m.x * m.x));
    }
    vec2 p = .5 + oct * 6.;
    ivec2 base = ivec2(floor(p));
    vec2 f = fract(p);
    vec4 w = vec4((1.-f.x)*(1.-f.y), f.x*(1.-f.y), (1.-f.x)*f.y, f.x*f.y);
    vec4 mean, spread;
    vec2 gather_uv = vec2(0);
    if (probe_depth_mode >= 2) {
        // RG8 stores exact gutter copies. Center the gather footprint so atlas-coordinate rounding
        // cannot select different neighbours; retain the original local interpolation fractions.
        gather_uv = (vec2(tile * 8 + base) + 1.) / atlas_extent;
        mean = textureGather(probe_moments, gather_uv, 0).wzxy;
    } else {
        // Legacy ASTC gutters were fitted independently, so read their interior copies explicitly.
        for (int i = 0; i < 4; ++i) {
            ivec2 at = tile * 8 + probe_depth_wrap(base + ivec2(i & 1, i >> 1));
            mean[i] = texelFetch(probe_moments, at, 0).r;
            spread[i] = texelFetch(probe_spread, at, 0).r;
        }
    }
    // Native RG16 gathers retain endpoint precision without bit unpacking or extra texture reads.
    if (probe_depth_mode == 3) {
        mean = mix(1. - 2. * (1. - mean) * (1. - mean),
                   2. * mean * mean, lessThanEqual(mean, vec4(.5)));
    }
    vec4 ranges = texelFetch(probe_depth_ranges, tile, 0);
    float average = dot(w, mean);
    float world_average = ranges.x + ranges.y * average;
    // The caller applies variance only behind the mean blocker; front receivers need no spread read.
    if (receiver_distance <= world_average) {
        return vec2(world_average, 0);
    }
    if (probe_depth_mode >= 2) {
        spread = textureGather(probe_moments, gather_uv, 1).wzxy;
    }
    // Decode each spread before applying the law of total variance.
    if (probe_depth_mode == 3) {
        spread *= spread;
    }
    vec4 delta = mean - vec4(average);
    vec4 world_mean = vec4(ranges.x) + ranges.y * mean;
    // Independent scalar quantization must not create impossible variance beyond the ray cap.
    vec4 within = min(ranges.z * ranges.z * spread * spread,
                      max(vec4(0), world_mean * (vec4(ranges.w) - world_mean)));
    float variance = ranges.y * ranges.y * dot(w, delta * delta) + dot(w, within);
    return vec2(world_average, variance);
}

// Standalone callers have no receiver setup from which to reuse the atlas extent.
vec2 probe_depth_sample(ivec2 tile, vec3 direction, float receiver_distance) {
    return probe_depth_sample(tile, direction, receiver_distance, vec2(textureSize(probe_irradiance, 0)));
}

// Diagnostic callers can request the complete distribution independently of receiver visibility.
vec2 probe_depth_sample(ivec2 tile, vec3 direction) {
    return probe_depth_sample(tile, direction, 1e30);
}

vec2 probe_axis(vec2 axis) { return dot(axis,axis)>.5 ? axis : vec2(1,0); }
vec3 probe_world(vec3 p,vec4 q) { if(dot(q,q)<.5)q=vec4(0,0,0,1);return p+2.*cross(q.xyz,cross(q.xyz,p)+q.w*p); }
vec3 probe_local(vec3 p,vec4 q) { return probe_world(p,vec4(-q.xyz,q.w)); }

void probe_grid_cell(
    vec3 receiver, vec3 origin, vec3 spacing, vec4 frame, vec3 dimensions,
    out ivec3 cell, out mp_vec3 fraction
) {
    vec3 coordinate = clamp(probe_local(receiver - origin,frame) / spacing, vec3(0.0), dimensions - 1.0);
    cell = min(ivec3(floor(coordinate)), ivec3(dimensions) - 2);
    fraction = mp_vec3(coordinate - vec3(cell));
}

ivec3 probe_corner_offset(int corner) {
    return ivec3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
}

float probe_corner_weight(mp_vec3 fraction, ivec3 high) {
    mp_vec3 f = mix(mp_vec3(1) - fraction, fraction, mp_vec3(high));
    return float(f.x * f.y * f.z);
}

ivec2 probe_metadata_tile(ivec3 at, vec3 dimensions, int index_offset) {
    int index = index_offset + at.x + int(dimensions.x) * (at.y + int(dimensions.y) * at.z);
    return ivec2(index % probe_tiles_x, index / probe_tiles_x);
}

float probe_wrap_weight(vec3 delta, float distance, vec3 n) {
    if (distance <= 1e-6) {
        return 1.0;
    }
    float wrap = max(0.05, (1.0 - dot(delta / distance, n)) * 0.5);
    return wrap * wrap;
}

// Use the same normal-weighted validity as sampling, before any occlusion tests.
float probe_grid_support(
    vec3 receiver, vec3 n, vec3 origin, vec3 spacing, vec4 frame, vec3 dimensions,
    int index_offset
) {
    ivec3 cell;
    mp_vec3 fraction;
    probe_grid_cell(receiver, origin, spacing, frame, dimensions, cell, fraction);
    float support = 0.0;
    float valid_support = 0.0;
    for (int corner = 0; corner < 8; ++corner) {
        ivec3 high = probe_corner_offset(corner);
        float weight = probe_corner_weight(fraction, high);
        if (weight <= 0.0) {
            continue;
        }
        ivec3 at = cell + high;
        vec4 metadata = texelFetch(probe_metadata, probe_metadata_tile(at, dimensions, index_offset), 0);
        vec3 position = origin + probe_world(vec3(at) * spacing + metadata.xyz, frame);
        vec3 delta = receiver - position;
        weight *= probe_wrap_weight(delta, length(delta), n);
        support += weight;
        if (metadata.w >= 0.5) {
            valid_support += weight;
        }
    }
    return support > 0.0 ? clamp(valid_support / support, 0.0, 1.0) : 0.0;
}

// Keep the irradiance power decode FP32: half SFU/conversion overhead regresses GI passes.
bool sample_probe_grid(
    vec3 p,
    vec3 n,
    vec3 surface_bias,
    vec3 origin,
    vec3 spacing,
    vec4 frame,
    vec3 dimensions,
    int index_offset,
    bool preserve_occlusion,
    out vec3 irradiance,
    out float confidence
) {
    irradiance = vec3(0.0);
    confidence = 0.0;
    vec3 coordinate = probe_local(p - origin,frame) / spacing;
    if (any(lessThan(coordinate, vec3(0.0))) || any(greaterThan(coordinate, dimensions - 1.0))) {
        return false;
    }
    vec3 receiver = p + surface_bias;
    // Select and interpolate the same biased receiver used for visibility.
    // Keep volume membership and the behind-surface guard at the real surface.
    ivec3 cell;
    mp_vec3 fraction;
    probe_grid_cell(receiver, origin, spacing, frame, dimensions, cell, fraction);
#ifdef OPENRAC_USE_FP16
    mp_vec3 short_irradiance = mp_vec3(0);
#endif
    float total = 0.0;
    float support = 0.0;
    float valid_support = 0.0;
    float facing_support = 0.0;
#ifdef OPENRAC_PROBE_RECEIVER_SETUP
    // These operands are identical for every corner. Preserve the original
    // tile-origin + 1 + offset, then divide ordering at each atlas lookup.
    vec2 irradiance_offset = probe_oct(n) * probe_resolution;
    vec2 atlas_extent = vec2(textureSize(probe_irradiance, 0));
#endif
    for (int corner = 0; corner < 8; ++corner) {
        ivec3 high = probe_corner_offset(corner);
        float weight = probe_corner_weight(fraction, high);
        ivec3 at = cell + high;
        ivec2 tile = probe_metadata_tile(at, dimensions, index_offset);
#ifndef OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE
        if (weight <= 0.0) {
            continue;
        }
#endif
        vec4 metadata = texelFetch(probe_metadata, tile, 0);
#ifdef OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE
        if (weight <= 0.0) {
            continue;
        }
#endif
        vec3 position = origin + probe_world(vec3(at) * spacing + metadata.xyz,frame);
        vec3 delta = receiver - position;
        float distance = length(delta);
        weight *= probe_wrap_weight(delta, distance, n);
        support += weight;
        if (metadata.w < 0.5) {
            continue;
        }
        valid_support += weight;
        // Reject probes behind the surface even when angularly filtered
        // depth moments miss a thin floor. Coplanar probes retain support.
        weight *= smoothstep(-0.1, 0.0, dot(position - p, n));
        facing_support += weight;
#ifndef OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE
        // Coverage counters above must include valid but blocked probes.
        // Their zero weight cannot contribute light, so skip both atlas reads.
        if (weight <= 0.0) {
            continue;
        }
#endif
#ifndef OPENRAC_PROBE_FAST
        if (distance > 1e-6) {
#ifdef OPENRAC_PROBE_RECEIVER_SETUP
            vec2 moments = probe_depth_sample(tile, delta / distance, distance, atlas_extent);
#else
            vec2 moments = probe_depth_sample(tile, delta / distance, distance);
#endif
            if (distance > moments.x) {
                // Preserve open-direction fill; reduce sparse uncertainty only behind the mean blocker.
                float variance = moments.y
                                 * (index_offset == 0 ? 0.5 : 1.0);
                float difference = distance - moments.x;
                float denominator = variance + difference * difference;
                float visibility = denominator > 0.0 ? variance / denominator : 0.0;
                weight *= visibility * visibility * visibility;
            }
        }
#endif
#ifndef OPENRAC_PROBE_ZERO_WEIGHT_REFERENCE
        if (weight <= 0.0) {
            continue;
        }
#endif
        // Partially decode to sqrt(E) for interpolation between probes.
#ifdef OPENRAC_PROBE_RECEIVER_SETUP
        vec2 irradiance_pixel = vec2(tile) * (probe_resolution + 2.0) + 1.0 + irradiance_offset;
        vec3 encoded = texture(probe_irradiance, irradiance_pixel / atlas_extent).rgb;
#else
        vec3 encoded = texture(probe_irradiance, probe_map_uv(tile, n)).rgb;
#endif
#ifdef OPENRAC_USE_FP16
        vec3 contribution=pow(max(encoded,vec3(0)),vec3(2.5))*weight;
        // Eight bounded taps fit FP16; preserve exceptional imported HDR in a wide side sum.
        if(all(lessThanEqual(contribution,vec3(4096)))) short_irradiance+=mp_vec3(contribution);
        else irradiance+=contribution;
#else
        irradiance += pow(max(encoded, vec3(0.0)), vec3(2.5)) * weight;
#endif
        total += weight;
    }
#ifdef OPENRAC_USE_FP16
    irradiance+=vec3(short_irradiance);
#endif
    if (valid_support <= 0.0) {
        return false;
    }
    confidence = clamp(valid_support / support, 0.0, 1.0);
    // Occluded probes must not pull in brighter fallback lighting. Only
    // missing probes affect cross-volume coverage blending.
    if (total <= 1e-8) {
        irradiance = vec3(0.0);
        return preserve_occlusion;
    }
    irradiance /= total;
    irradiance *= irradiance;  // Return to linear before visibility and volume fades.
    if (preserve_occlusion) {
        irradiance *= smoothstep(0.0, 0.1, total / facing_support);
    }
    return true;
}

uint probe_candidate_word(ivec2 pixel, int word) {
    if (probe_gpu_selection == 2 || any(lessThan(pixel, ivec2(0)))
        || any(greaterThanEqual(pixel, ivec2(probe_tile_extent)))) {
        return ~0u;
    }
    ivec2 tile = pixel / 16;
    int tiles_x = (int(probe_tile_extent.x) + 15) / 16;
    int broad_offset = probe_gpu_selection == 3
        ? tiles_x * ((int(probe_tile_extent.y) + 15) / 16) * 4 : 0;
    return texelFetch(
               probe_region_masks,
               129 + broad_offset + (tile.y * tiles_x + tile.x) * 4 + word
    )
        .r;
}

bool probe_region_precedes(float score, int id, float other_score, int other_id) {
    return score > other_score || (score == other_score && id < other_id);
}

float probe_region_boundary(vec3 coordinate, vec3 dimensions) {
    vec3 edge = min(coordinate, (dimensions - 1.0 - coordinate) * vec3(1.0, 1.0, 0.5));
    return smoothstep(0.0, 1.0, min(edge.x, min(edge.y, edge.z)));
}

ivec3 probe_choose_regions(vec3 p, vec3 n, vec3 receiver) {
#ifdef OPENRAC_PROBE_FAST
    const int last = 0;
#else
    const int last = 2;
#endif
    int count = int(texelFetch(probe_region_masks, 0).r);
    ivec3 best = ivec3(-1);
    // Read probe metadata for ranking only when more grids overlap than we can sample.
    for (int pass = 0; pass < 2; ++pass) {
        best = ivec3(-1);
        vec3 scores = vec3(0);
        bool overflow = false;
        for (int word = 0; word < (count + 31) / 32 && !overflow; ++word) {
#ifdef OPENRAC_PROBE_PIXEL
            uint bits = probe_candidate_word(OPENRAC_PROBE_PIXEL, word);
#else
            uint bits = probe_candidate_word(ivec2(gl_FragCoord.xy), word);
#endif
            while (bits != 0u) {
                int slot = word * 32 + findLSB(bits);
                bits &= bits - 1u;
                if (slot >= count) {
                    continue;
                }
                int id = int(texelFetch(probe_region_masks, 1 + slot).r);
                vec4 origin = probe_regions[id * 4];
                vec3 step = probe_regions[id * 4 + 1].xyz;
                vec3 dimensions = probe_regions[id * 4 + 2].xyz;
                vec4 frame = probe_regions[id * 4 + 3];
                vec3 coordinate = probe_local(p - origin.xyz, frame) / step;
                float influence = probe_region_boundary(coordinate, dimensions);
                float score = influence / (step.x * step.y * step.z);
                if (score <= 0.0) {
                    continue;
                }
                if (pass == 0 && best[last] >= 0) {
                    overflow = true;
                    break;
                }
                // The geometric score is an upper bound, even if every tap is valid.
                if (!probe_region_precedes(score, id, scores[last], best[last])) {
                    continue;
                }
                if (pass != 0) {
                    float support = probe_grid_support(
                        receiver, n, origin.xyz, step, frame, dimensions, int(origin.w)
                    );
                    score *= smoothstep(0.0, 1.0, support);
                    if (score <= 0.0 || !probe_region_precedes(score, id, scores[last], best[last])) {
                        continue;
                    }
                }
                if (probe_region_precedes(score, id, scores.x, best.x)) {
                    best.z = best.y;
                    scores.z = scores.y;
                    best.y = best.x;
                    scores.y = scores.x;
                    best.x = id;
                    scores.x = score;
                } else if (probe_region_precedes(score, id, scores.y, best.y)) {
                    best.z = best.y;
                    scores.z = scores.y;
                    best.y = id;
                    scores.y = score;
                } else {
                    best.z = id;
                    scores.z = score;
                }
            }
        }
        if (!overflow) {
            break;
        }
    }
    return best;
}

bool sample_probe_irradiance(
    vec3 p, vec3 n, vec3 surface_bias, out vec3 irradiance, out float dense_weight
) {
    vec3 locals = vec3(0.0);
    float total = 0.0;
    float confidence = 0.0;
    ivec3 chosen = ivec3(-1);
    if (probe_gpu_selection != 0) {
        chosen = probe_choose_regions(p, n, p + surface_bias);
    }
#ifdef OPENRAC_PROBE_FAST
    // Blended surfaces read only the best volume (Enhanced, lossy).
    const int slots = 1;
#else
    const int slots = 3;
#endif
    for (int slot = 0; slot < slots; ++slot) {
        int id = chosen[slot];
        if (probe_gpu_selection != 0 && id < 0) {
            continue;
        }
        vec3 origin = probe_dense_origin[slot];
        float weight = probe_dense_weight[slot];
        vec3 spacing = probe_dense_spacing[slot];
        vec4 frame = probe_dense_frame[slot];
        vec3 dimensions = probe_dense_dimensions[slot];
        int offset = probe_dense_offset[slot];
        if (probe_gpu_selection != 0) {
            origin = probe_regions[id * 4].xyz;
            weight = 1.0;
            spacing = probe_regions[id * 4 + 1].xyz;
            dimensions = probe_regions[id * 4 + 2].xyz;
            offset = int(probe_regions[id * 4].w);
            frame = probe_regions[id*4+3];
        }
        if (weight <= 0.0) {
            continue;
        }
        vec3 coordinate = probe_local(p - origin,frame) / spacing;
        float boundary = probe_region_boundary(coordinate, dimensions) * weight;
        // Zero-influence borders cannot contribute even when their probes are valid.
        if (boundary <= 0.0) {
            continue;
        }
        vec3 local;
        bool local_valid = sample_probe_grid(
            p, n, surface_bias, origin, spacing, frame, dimensions, offset, true, local, confidence
        );
        if (local_valid) {
            float blend = boundary * smoothstep(0.0, 1.0, confidence);
            locals += local * blend;
            total += blend;
        }
    }
    dense_weight = min(total, 1.0);
    if (total >= 1.0) {
        irradiance = locals / total;
        return true;
    }
    bool base_valid = sample_probe_grid(
        p,
        n,
        surface_bias,
        probe_origin,
        probe_spacing,
        probe_frame,
        probe_dimensions,
        0,
        true,
        irradiance,
        confidence
    );
    if (total > 0.0) {
        if (!base_valid) {
            irradiance = locals / total;
            dense_weight = 1.0;
            return true;
        }
        irradiance = mix(irradiance, locals / total, dense_weight);
    }
    return base_valid;
}

bool sample_probe_irradiance(vec3 p, vec3 n, vec3 surface_bias, out vec3 irradiance) {
    float dense_weight;
    return sample_probe_irradiance(p, n, surface_bias, irradiance, dense_weight);
}

// Reference/fixture entry point retains the original normal-only bias.
bool sample_probe_irradiance(vec3 p, vec3 n, out vec3 irradiance) {
    return sample_probe_irradiance(p, n, n * 0.02, irradiance);
}

vec3 probe_surface_bias(vec3 normal, vec3 toward_camera) {
    float squared = dot(toward_camera, toward_camera);
    vec3 view_direction = squared > 1e-12 ? toward_camera * inversesqrt(squared) : vec3(0.0);
    return probe_normal_bias * normal + probe_view_bias * view_direction;
}

vec3 probe_unit(vec3 v) {
    float squared = dot(v, v);
    return squared > 1e-12 ? v * inversesqrt(squared) : vec3(0.0);
}

// Interpolate comparison results, never raw depths: a nearest-depth PCF
// kernel otherwise jumps a whole texel when the receiver moves slightly.
float shadow_bilinear_rect(sampler2D map, ivec4 rect, vec3 position, float bias, vec2 slope) {
    ivec2 size = rect.zw;
    vec2 pixel = position.xy * vec2(size) - 0.5;
    ivec2 base = ivec2(floor(pixel));
    vec2 f = fract(pixel);
    float result = 0.0;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            ivec2 at = base + ivec2(x, y);
            vec2 weight = mix(vec2(1) - f, f, vec2(x, y));
            bool outside = any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, size));
            float receiver = position.z + dot(slope, (vec2(at) + 0.5) / vec2(size) - position.xy);
            float visibility = 1.0;
            if (!outside) {
                visibility = receiver + bias >= texelFetch(map, rect.xy + at, 0).r ? 1.0 : 0.0;
            }
            result += visibility * weight.x * weight.y;
        }
    }
    return result;
}

// Retained comparison path: nine bilinear taps, 36 depth reads.
float shadow_pcf_reference_rect(sampler2D map, ivec4 rect, vec3 position, float bias, vec2 slope, bool tent) {
    vec2 texel = 1.0 / vec2(rect.zw);
    float result = 0.0, total = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 offset = vec2(x, y) * texel;
            float weight = tent ? float((2 - abs(x)) * (2 - abs(y))) : 1.0;
            result +=
                weight
                * shadow_bilinear_rect(map, rect, position + vec3(offset, dot(slope, offset)), bias, slope);
            total += weight;
        }
    }
    return result / total;
}

// Convolve the three kernel weights with the bilinear weights on each axis.
// The 4x4 path reads each unique depth once, including at borders.
float shadow_pcf_unique_rect(sampler2D map, ivec4 rect, vec3 position, float bias, vec2 slope, bool tent) {
    ivec2 size = rect.zw;
    vec2 pixel = position.xy * vec2(size) - 0.5;
    ivec2 base = ivec2(floor(pixel)) - 1;
    vec2 f = fract(pixel);
    // Both kernels retain FP32 weights so bilinear and gathered sums agree.
    vec4 wx = vec4(1.0 - f.x, 1.0, 1.0, f.x);
    vec4 wy = vec4(1.0 - f.y, 1.0, 1.0, f.y);
    if (tent) {
        wx.y += 1.0 - f.x;
        wx.z += f.x;
        wy.y += 1.0 - f.y;
        wy.z += f.y;
    }
#ifdef OPENRAC_SHADOW_GATHER
    // Four 2x2 gathers cover exactly the same 4x4 texels. GLSL gather
    // component order is (low x/high y, high/high, high/low, low/low).
    vec2 inverse_size = 1.0 / vec2(textureSize(map, 0));
    vec4 depths[4];
    depths[0] = textureGather(map, (vec2(rect.xy + base) + vec2(1.0, 1.0)) * inverse_size, 0);
    depths[1] = textureGather(map, (vec2(rect.xy + base) + vec2(3.0, 1.0)) * inverse_size, 0);
    depths[2] = textureGather(map, (vec2(rect.xy + base) + vec2(1.0, 3.0)) * inverse_size, 0);
    depths[3] = textureGather(map, (vec2(rect.xy + base) + vec2(3.0, 3.0)) * inverse_size, 0);
#endif
    float result = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            ivec2 at = base + ivec2(x, y);
            float visibility = 1.0;
            if (all(greaterThanEqual(at, ivec2(0))) && all(lessThan(at, size))) {
                vec2 centre = (vec2(at) + 0.5) / vec2(size);
                float receiver = position.z + dot(slope, centre - position.xy);
#ifdef OPENRAC_SHADOW_GATHER
                int component = (y & 1) != 0 ? (x & 1) : 3 - (x & 1);
                float depth = depths[(y >> 1) * 2 + (x >> 1)][component];
#else
                float depth = texelFetch(map, rect.xy + at, 0).r;
#endif
                visibility = receiver + bias >= depth ? 1.0 : 0.0;
            }
            result += visibility * wx[x] * wy[y];
        }
    }
    return result / (tent ? 16.0 : 9.0);
}

float shadow_pcf_kernel_rect(sampler2D map, ivec4 rect, vec3 position, float bias, vec2 slope, bool tent) {
#if defined(OPENRAC_PROBE_FAST) || defined(OPENRAC_CHEAP_SHADOWS)
    // Blended surfaces, and shadow filtering Fast: four taps instead of the wide kernel (lossy).
    return shadow_bilinear_rect(map, rect, position, bias, slope);
#elif defined(OPENRAC_SHADOW_FILTER_REFERENCE)
    return shadow_pcf_reference_rect(map, rect, position, bias, slope, tent);
#else
    return shadow_pcf_unique_rect(map, rect, position, bias, slope, tent);
#endif
}

bool shadow_uses_atlas(int view) {
    bool separate = view < 4 && (sun_shadow_separate_maps & (1 << view)) != 0;
    return shadow_atlas_enabled != 0 && !separate;
}

ivec4 shadow_map_rect(sampler2D map, int view) {
    return shadow_uses_atlas(view) ? ivec4(shadow_atlas_rects[view])
                                  : ivec4(0, 0, textureSize(map, 0));
}
float shadow_bilinear(sampler2D map, vec3 p, float bias, vec2 slope) {
    return shadow_bilinear_rect(map, ivec4(0, 0, textureSize(map, 0)), p, bias, slope);
}
float shadow_pcf_reference(sampler2D map, vec3 p, float bias, vec2 slope, bool tent) {
    return shadow_pcf_reference_rect(map, ivec4(0, 0, textureSize(map, 0)), p, bias, slope, tent);
}
float shadow_pcf_unique(sampler2D map, vec3 p, float bias, vec2 slope, bool tent) {
    return shadow_pcf_unique_rect(map, ivec4(0, 0, textureSize(map, 0)), p, bias, slope, tent);
}
float shadow_pcf_kernel(sampler2D map, vec3 p, float bias, vec2 slope, bool tent) {
    return shadow_pcf_kernel_rect(map, ivec4(0, 0, textureSize(map, 0)), p, bias, slope, tent);
}

bool hero_shadow_applies(vec3 n) {
    return hero_shadow_enabled != 0
           && ((hero_shadow_airborne == 0 && hero_shadow_air_blend <= 0.0)
               || (hero_shadow_receiver == 0 && n.z + dot(n, hero_shadow_up_offset) >= 0.1));
}

// Resolve visibility independently of the receiving object. Early lighting
// stores this once; the surface shader still excludes Ratchet while airborne.
float hero_shadow_sample(vec3 p, vec3 n) {
    if (hero_shadow_enabled == 0) {
        return 1.0;
    }
    vec4 clip = hero_shadow_matrix * vec4(p + n * 0.01, 1.0);
    vec3 position = clip.xyz / clip.w * 0.5 + 0.5;
    if (any(lessThan(position, vec3(0.0))) || any(greaterThan(position, vec3(1.0)))) {
        return 1.0;
    }
    return shadow_pcf_kernel_rect(hero_shadow_map, shadow_map_rect(hero_shadow_map, 4), position, 0.00025, vec2(0.0), false);
}

float hero_shadow_visibility(vec3 p, vec3 n) {
    return hero_shadow_applies(n) ? hero_shadow_sample(p, n) : 1.0;
}

// The sun cascades' normal offset and depth bias, in texels of the cascade sampled.
const float kSunNormalOffsetTexels = 1.0;
const float kSunDepthBiasTexels = 0.5;

bool sun_shadow_receiver(
    int width, mat4 matrix, vec3 p, vec3 n, vec3 plane_normal,
    out vec3 position, out float bias, out vec2 slope
) {
    // The orthographic rows are scaled orthogonal light-space axes.
    vec3 row_x = vec3(matrix[0].x, matrix[1].x, matrix[2].x);
    vec3 row_y = vec3(matrix[0].y, matrix[1].y, matrix[2].y);
    vec3 row_z = vec3(matrix[0].z, matrix[1].z, matrix[2].z);
    // One of this cascade's texels in world units: a far cascade's are thirty times the nearest's.
    // The normal offset and depth bias follow it, so the far cascades do not shadow their own
    // receivers in speckles and stair steps; the nearest keeps its fixed 0.025 and 0.01.
    float texel = 2.0 / (length(row_x) * float(width));
    position =
        (matrix * vec4(p + n * max(0.025, kSunNormalOffsetTexels * texel), 1.0)).xyz * 0.5 + 0.5;
    if (any(lessThan(position, vec3(0.0))) || any(greaterThan(position, vec3(1.0)))) {
        return false;
    }
    // Receiver-plane depth follows the geometric face across PCF taps.
    vec3 plane = vec3(
        dot(row_x, plane_normal) / dot(row_x, row_x),
        dot(row_y, plane_normal) / dot(row_y, row_y),
        dot(row_z, plane_normal) / dot(row_z, row_z)
    );
    slope =
        abs(plane.z) > 1e-5 ? clamp(-plane.xy / plane.z, vec2(-2.0), vec2(2.0)) : vec2(0.0);
    // A world-space bias (half a texel of the cascade, at least 0.01) avoids detachment growing
    // with whole-level depth.
    bias = length(row_z) * 0.5 * max(0.01, kSunDepthBiasTexels * texel);
    return true;
}

float sun_shadow_pcf_rect(sampler2D map, ivec4 rect, vec3 position, float bias, vec2 slope) {
#if !defined(OPENRAC_PROBE_FAST) && !defined(OPENRAC_CHEAP_SHADOWS)
    if (sun_shadow_fast != 0) {
        return shadow_bilinear_rect(map, rect, position, bias, slope);
    }
#endif
    return shadow_pcf_kernel_rect(map, rect, position, bias, slope, true);
}

float sun_shadow_pcf(sampler2D map, mat4 matrix, vec3 p, vec3 n, vec3 normal) {
    ivec4 rect = ivec4(0, 0, textureSize(map, 0));
    vec3 position;
    float bias;
    vec2 slope;
    if (!sun_shadow_receiver(rect.z, matrix, p, n, normal, position, bias, slope)) {
        return 1.0;
    }
    return sun_shadow_pcf_rect(map, rect, position, bias, slope);
}

ivec4 sun_cascade_rect(int cascade) {
    if (shadow_uses_atlas(cascade)) {
        return ivec4(shadow_atlas_rects[cascade]);
    }
    ivec2 size;
    if (cascade == 0) {
        size = textureSize(sun_shadow_map0, 0);
    } else if (cascade == 1) {
        size = textureSize(sun_shadow_map1, 0);
    } else if (cascade == 2) {
        size = textureSize(sun_shadow_map2, 0);
    } else {
        size = textureSize(sun_shadow_map3, 0);
    }
    return ivec4(0, 0, size);
}

float sun_cascade_visibility(int cascade, vec3 p, vec3 n, vec3 plane_normal) {
    ivec4 rect = sun_cascade_rect(cascade);
    vec3 position;
    float bias;
    vec2 slope;
    // The receiver math is shared by all four sampler branches.
    if (!sun_shadow_receiver(rect.z, sun_shadow_matrix[cascade], p, n, plane_normal,
                             position, bias, slope)) {
        return 1.0;
    }
    if (cascade == 0) {
        return sun_shadow_pcf_rect(sun_shadow_map0, rect, position, bias, slope);
    }
    if (cascade == 1) {
        return sun_shadow_pcf_rect(sun_shadow_map1, rect, position, bias, slope);
    }
    if (cascade == 2) {
        return sun_shadow_pcf_rect(sun_shadow_map2, rect, position, bias, slope);
    }
    return sun_shadow_pcf_rect(sun_shadow_map3, rect, position, bias, slope);
}

float directional_cascade_visibility(vec3 p, vec3 n, vec3 plane_normal, int first, int count,
                                     float near_distance, vec4 ends) {
    float distance = -(sun_shadow_view * vec4(p, 1.0)).z;
    int last = count - 1;
    if (distance < near_distance || distance >= ends[last]) {
        return 1.0;
    }
    int cascade = distance < ends.x ? 0 : (distance < ends.y ? 1 : (distance < ends.z ? 2 : 3));
    int samples = 1;
    // The fill's outer edge fades even with fast shadow filtering.
    bool transition = first != 0 && cascade == last;
#if !defined(OPENRAC_PROBE_FAST) && !defined(OPENRAC_CHEAP_SHADOWS)
    transition = transition || sun_shadow_fast == 0;
#endif
    float blend = 0.0;
    if (transition) {
        float start = cascade == 0 ? near_distance : ends[cascade - 1];
        blend = smoothstep(mix(start, ends[cascade], 0.9), ends[cascade], distance);
        if (blend > 0.0 && cascade < last) {
            samples = 2;
        }
    }
    // Sample both sides of the blend through one call site so the filter is inlined once.
    float visibility = 1.0;
    float next = 1.0;
    for (int tap = 0; tap < samples; ++tap) {
        float sampled = sun_cascade_visibility(first + cascade + tap, p, n, plane_normal);
        if (tap == 0) {
            visibility = sampled;
        } else {
            next = sampled;
        }
    }
    return mix(visibility, next, blend);
}

float sun_shadow_visibility(vec3 p, vec3 n, vec3 plane_normal) {
    if (sun_shadow_enabled == 0) {
        return 1.0;
    }
    return directional_cascade_visibility(p, n, plane_normal, 0, sun_shadow_count,
                                          sun_shadow_near, sun_shadow_ends);
}

float fill_shadow_visibility(vec3 p, vec3 n) {
    if (fill_shadow_count == 0) {
        return 1.0;
    }
    float visibility = directional_cascade_visibility(p, n, n, sun_shadow_count, fill_shadow_count,
                                                       fill_shadow_near, fill_shadow_ends);
    if (ship_fill_shadow_enabled != 0) {
        visibility = min(visibility, sun_cascade_visibility(3, p, n, n));
    }
    return visibility;
}

// Legacy diffuse has no separate direct light channel. Its floor keeps authored ambient light.
float probe_fallback_diffuse_shadow(float visibility) {
#ifdef OPENRAC_CLOUD_SHADOWS
    visibility *= cloud_sun_attenuation;
#endif
    return mix(0.1, 1.0, visibility);
}

// Clouds attenuate the visible sun above the artistic shadow floor.
vec3 probe_shadowed_directional(
    vec3 directional, vec3 cloud_loss, float visibility, float shadow_floor
) {
    return directional * shadow_floor
           + (directional - cloud_loss) * ((1.0 - shadow_floor) * visibility);
}

vec3 probe_shadowed_directional_pair(
    vec3 directional, vec3 fill, vec3 cloud_loss, float sun_visibility,
    float fill_visibility, float shadow_floor
) {
    return probe_shadowed_directional(directional, cloud_loss, sun_visibility, shadow_floor)
           + fill * ((1.0 - shadow_floor) * (fill_visibility - sun_visibility));
}

// Classic receivers retain the game's per-object selection. Enhanced uses the level-wide pair.
void probe_directional_light(int light, vec4 selector, out vec4 colour, out vec3 travel) {
    int offset = light * 2;
    if (probe_mode != 0) {
        colour = level_directional_lights[offset];
        travel = level_directional_lights[offset + 1].xyz;
    } else {
        int a = (int(selector.x + 0.5) & 15) * 4 + offset;
        int b = (int(selector.y + 0.5) & 15) * 4 + offset;
        float blend = clamp(selector.z, 0.0, 1.0);
        colour = mix(light_sets[a], light_sets[b], blend);
        travel = mix(light_sets[a + 1].xyz, light_sets[b + 1].xyz, blend);
    }
    if (light == 0 && probe_sunlight_direction.w != 0.0) travel = probe_sunlight_direction.xyz;
    if (light == 1 && fill_shadow_count > 0) travel = fill_shadow_direction;
}

#ifdef OPENRAC_SHADING_BRDF
vec3 surface_specular_direct(vec3 p,vec3 n,vec3 eye,vec4 selector,float visibility,
                             float fill_visibility,float roughness,vec3 f0) {
    vec3 result=vec3(0);
    for(int light=0;light<2;++light) {
        vec4 colour;
        vec3 travel;
        probe_directional_light(light, selector, colour, travel);
        travel = probe_unit(travel);
        vec3 radiance = max(colour.rgb, vec3(0));
        vec3 cloud_loss = vec3(0.0);
        if(light==0) {
            radiance*=probe_sunlight_scale;
#ifdef OPENRAC_CLOUD_SHADOWS
            cloud_loss = radiance * (1.0 - cloud_sun_attenuation);
#endif
        }
        result += probe_shadowed_directional(
                      radiance, cloud_loss, light == 0 ? visibility : fill_visibility, .1
                  )
                  * ggx_specular(n, eye, -travel, roughness, f0);
    }
    if (probe_terrain_directional_only != 0) return result;
    LOCAL_LIGHT_LOOP(i) {
        vec3 delta=LOCAL_POSITION(i).xyz-p;
        float radius=LOCAL_POSITION(i).w,distance=length(delta);
        if(radius<=0. || distance>=radius || distance<1e-6) continue;
        vec3 radiance=max(LOCAL_COLOUR(i).rgb,vec3(0))*LOCAL_ATTENUATION(distance,radius)*LOCAL_CONE(i,delta/distance);
        result+=radiance*ggx_specular(n,eye,delta/distance,
                    roughness,f0);
    }
    return result;
}
#endif

// Split full directional and local radiance, and report how much of the primary light clouds remove.
void probe_direct_parts(
    vec3 p, vec3 n, vec4 selector, out vec3 directional, out vec3 local, out vec3 cloud_loss,
    out vec3 fill
) {
    directional = vec3(0.0);
    local = vec3(0.0);
    cloud_loss = vec3(0.0);
    fill = vec3(0.0);
    for (int light = 0; light < 2; ++light) {
        vec4 colour;
        vec3 direction;
        probe_directional_light(light, selector, colour, direction);
        direction = probe_unit(direction);
        float d = float(dot(mp_vec3(-direction), mp_vec3(n)));
        float response = probe_backlight != 0 ? max(d, -abs(colour.w) * d) : max(d, 0.0);
        // Both the primary sun and secondary directional fill retain 10%.
        vec3 correction = light == 0 ? probe_sunlight_scale : vec3(1.0);
        // Authored light colours are byte-scaled and sunlight correction is bounded to 0..4.
        // Keep the multi-light sum and all positions/distances/visibility decisions FP32.
        mp_vec3 contribution = max(mp_vec3(colour.rgb), mp_vec3(0)) * mp_vec3(correction)
            * mp_float(response);
        directional += vec3(contribution);
        if (light == 1) {
            fill = vec3(contribution);
        }
#ifdef OPENRAC_CLOUD_SHADOWS
        if (light == 0) {
            cloud_loss = vec3(contribution) * (1.0 - cloud_sun_attenuation);
        }
#endif
    }
    if (probe_terrain_directional_only != 0) return;
    LOCAL_LIGHT_LOOP(i) {
        vec3 delta = LOCAL_POSITION(i).xyz - p;
        float radius = LOCAL_POSITION(i).w;
        float distance = length(delta);
        if (radius <= 0.0 || distance >= radius || distance <= 1e-6) {
            continue;
        }
        float d = float(dot(mp_vec3(delta / distance), mp_vec3(n)));
        float response =
            probe_backlight != 0 ? max(d, -abs(LOCAL_COLOUR(i).w) * d) : max(d, 0.0);
#ifdef OPENRAC_FORWARD_PLUS
        // Authored radiance can exceed FP16; narrow only the bounded angular/range weights.
        if(i>=8) {
            mp_float weight=mp_float(response)*mp_float(LOCAL_ATTENUATION(distance,radius))
                            *mp_float(LOCAL_CONE(i,delta/distance));
            local+=max(LOCAL_COLOUR(i).rgb,vec3(0))*float(weight);
            continue;
        }
#endif
        mp_vec3 contribution = max(mp_vec3(LOCAL_COLOUR(i).rgb), mp_vec3(0))
            * mp_float(response) * mp_float(LOCAL_ATTENUATION(distance,radius)) * mp_float(LOCAL_CONE(i,delta/distance));
        local += vec3(contribution);
    }
}

vec3 probe_direct(vec3 p, vec3 n, vec4 selector, float visibility) {
    vec3 directional, local, cloud_loss, fill;
    probe_direct_parts(p, n, selector, directional, local, cloud_loss, fill);
    return probe_shadowed_directional(directional, cloud_loss, visibility, 0.1) + local;
}

// Keep the display transfer curves FP32: chained half powers amplify byte-level banding.
vec3 probe_linear(vec3 c) {
    c = max(c, vec3(0.0));
    return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, lessThanEqual(c, vec3(0.04045)));
}

vec3 probe_display_unclamped(vec3 c) {
    c = max(c, vec3(0.0));
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92,
               lessThanEqual(c, vec3(0.0031308)));
}

vec3 probe_display(vec3 c) {
    return clamp(probe_display_unclamped(c), 0.0, 1.0);
}
