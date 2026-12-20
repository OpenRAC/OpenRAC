// SPDX-License-Identifier: GPL-3.0-or-later
// Shared fragment sampler; CPU reference: lighting/probes.cpp. All coordinates
// and distance moments are in game world units. Atlas stores E^(1/5), where E
// is full irradiance, not E/pi. Sampling returns linear E.
uniform sampler2D probe_irradiance;
uniform sampler2D probe_moments;
uniform sampler2D probe_depth_ranges;
// Zero reads moments, one local ASTC, two linear RG8 and three curved RG16 UNORM.
// The switches every Vulkan pipeline fixes as constants (pipeline variants).
// openrac_mode: probe_retail_anchor probe_has_bricks probe_mode probe_receiver
// openrac_mode: probe_backlight sun_shadow_separate_maps shadow_atlas_enabled sun_shadow_enabled
// openrac_mode: hero_shadow_enabled sun_shadow_fast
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
uniform int probe_has_bricks;
// The resident lookup has one parent hash followed by quarter-cell tables.
layout(std430, binding = 11) readonly buffer ProbeBrickLookup {
    uvec4 probe_brick_words[];
};
uniform int probe_brick_debug;
uniform uint probe_bucket_reciprocal;
uniform uint probe_slot_reciprocal;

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
    vec2 folded = (1.0 - abs(p.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(p, vec2(0.0)));
    p = mix(p, folded, bvec2(n.z < 0.0));
    return p * 0.5 + 0.5;
}

vec2 probe_map_uv(ivec2 tile, vec3 direction) {
    vec2 pixel = vec2(tile) * (probe_resolution + 2.0) + 1.0 + probe_oct(direction) * probe_resolution;
    return pixel / vec2(textureSize(probe_irradiance, 0));
}

// Hardware-filtered normalized mean and variance.
vec2 probe_depth_sample(ivec2 tile, vec3 direction, vec2 atlas_extent) {
    vec2 pixel = vec2(tile) * (probe_resolution + 2.0) + 1.0 + probe_oct(direction) * probe_resolution;
    vec2 moments = textureLod(probe_moments, pixel / atlas_extent, 0.0).rg;
    return vec2(moments.x, max(0.0, 2.0 * moments.y - moments.x * moments.x));
}

// Standalone callers have no receiver setup from which to reuse the atlas extent.
vec2 probe_depth_sample(ivec2 tile, vec3 direction) {
    return probe_depth_sample(tile, direction, vec2(textureSize(probe_irradiance, 0)));
}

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

ivec2 probe_metadata_tile(ivec3 at) {
    int index = at.x + int(probe_dimensions.x) * (at.y + int(probe_dimensions.y) * at.z);
    return ivec2(index % probe_tiles_x, index / probe_tiles_x);
}

float probe_wrap_weight(vec3 delta, float distance, vec3 n) {
    if (distance <= 1e-6) {
        return 1.0;
    }
    float wrap = max(0.05, (1.0 - dot(delta / distance, n)) * 0.5);
    return wrap * wrap;
}

float probe_visibility_weight(float distance, vec2 moments, vec2 ranges, bool sparse) {
    // Preserve open-direction fill. Reduce sparse uncertainty behind the mean blocker.
    float variance = moments.y * (sparse ? 0.5 : 1.0);
    // Both world variance and the squared distance from the mean contain the same scale².
    // Normalize the receiver using the precomputed reciprocal and cancel that factor.
    float difference = (distance - ranges.x) * ranges.y - moments.x;
    float denominator = variance + difference * difference;
    float visibility = variance / mix(1.0, denominator, denominator > 0.0);
    return mix(1.0, visibility * visibility * visibility, difference > 0.0);
}

// Keep the irradiance power decode FP32: half SFU/conversion overhead regresses GI passes.
bool sample_probe_sparse(
    vec3 p,
    vec3 n,
    vec3 surface_bias,
    out vec3 irradiance
) {
    irradiance = vec3(0.0);
    vec3 coordinate = probe_local(p - probe_origin, probe_frame) / probe_spacing;
    if (any(lessThan(coordinate, vec3(0.0))) || any(greaterThan(coordinate, probe_dimensions - 1.0))) {
        return false;
    }
    vec3 receiver = p + surface_bias;
    // Select and interpolate the same biased receiver used for visibility.
    // Keep volume membership and the behind-surface guard at the real surface.
    ivec3 cell;
    mp_vec3 fraction;
    probe_grid_cell(receiver, probe_origin, probe_spacing, probe_frame, probe_dimensions, cell, fraction);
#ifdef OPENRAC_USE_FP16
    mp_vec3 short_irradiance = mp_vec3(0);
#endif
    float total = 0.0;
    float valid_support = 0.0;
    float facing_support = 0.0;
    // These operands are identical for every corner. Preserve the original
    // tile-origin + 1 + offset, then divide ordering at each atlas lookup.
    vec2 irradiance_offset = probe_oct(n) * probe_resolution;
    vec2 atlas_extent = vec2(textureSize(probe_irradiance, 0));
    for (int corner = 0; corner < 8; ++corner) {
        ivec3 high = probe_corner_offset(corner);
        float weight = probe_corner_weight(fraction, high);
        ivec3 at = cell + high;
        ivec2 tile = probe_metadata_tile(at);
        if (weight <= 0.0) {
            continue;
        }
        vec4 metadata = texelFetch(probe_metadata, tile, 0);
        vec3 position = probe_origin + probe_world(vec3(at) * probe_spacing + metadata.xyz, probe_frame);
        vec3 delta = receiver - position;
        float distance = length(delta);
        weight *= probe_wrap_weight(delta, distance, n);
        if (metadata.w < 0.5) {
            continue;
        }
        valid_support += weight;
        // Reject probes behind the surface even when angularly filtered
        // depth moments miss a thin floor. Coplanar probes retain support.
        weight *= smoothstep(-0.1, 0.0, dot(position - p, n));
        facing_support += weight;
        // Coverage counters above must include valid but blocked probes.
        // Their zero weight cannot contribute light, so skip both atlas reads.
        if (weight <= 0.0) {
            continue;
        }
#ifndef OPENRAC_PROBE_FAST
        if (distance > 1e-6) {
            vec2 moments = probe_depth_sample(tile, delta, atlas_extent);
            vec2 ranges = texelFetch(probe_depth_ranges, tile, 0).xy;
            weight *= probe_visibility_weight(distance, moments, ranges, true);
        }
#endif
        if (weight <= 0.0) {
            continue;
        }
        // Partially decode to sqrt(E) for interpolation between probes.
        vec2 irradiance_pixel = vec2(tile) * (probe_resolution + 2.0) + 1.0 + irradiance_offset;
        vec3 encoded = texture(probe_irradiance, irradiance_pixel / atlas_extent).rgb;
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
    // Occluded probes must not pull in brighter fallback lighting. Only
    // missing probes affect cross-volume coverage blending.
    if (total <= 1e-8) {
        irradiance = vec3(0.0);
        return true;
    }
    irradiance /= total;
    irradiance *= irradiance;  // Return to linear before visibility and volume fades.
    irradiance *= smoothstep(0.0, 0.1, total / facing_support);
    return true;
}

uint probe_brick_word(uint at) {
    return probe_brick_words[at >> 2u][at & 3u];
}

uint probe_brick_id(uint at, uint index, bool narrow) {
    uint packed_id = probe_brick_word(at + (narrow ? index / 2u : index));
    return narrow ? (packed_id >> ((index & 1u) * 16u)) & 65535u : packed_id;
}

uint probe_region_hash(uint key) {
    key ^= key >> 16u;
    key *= 0x7feb352du;
    key ^= key >> 15u;
    key *= 0x846ca68bu;
    return key ^ (key >> 16u);
}

// The high half of value * floor((2^32 - 1) / divisor) underestimates the
// quotient by at most one. Correct the remainder once to obtain exact modulo.
uint probe_hash_modulo(uint value, uint divisor, uint reciprocal) {
    uint quotient, low;
    umulExtended(value, reciprocal, quotient, low);
    uint remainder = value - quotient * divisor;
    return remainder >= divisor ? remainder - divisor : remainder;
}

uint probe_brick_region(uint base, uint key, out uint parent_slot) {
    uint buckets = probe_brick_word(22u), count = probe_brick_word(23u);
    uint seed = probe_brick_word(base + probe_hash_modulo(probe_region_hash(key), buckets,
                                                        probe_bucket_reciprocal));
    uint slot = (seed & 0x80000000u) != 0u
                    ? seed & 0x7fffffffu
                    : probe_hash_modulo(probe_region_hash(key ^ (seed * 0x9e3779b9u)), count,
                                        probe_slot_reciprocal);
    uint at = base + buckets + 2u * slot;
    bool found = probe_brick_word(at) == key + 1u;
    parent_slot = found ? slot : 0xffffffffu;
    return found ? probe_brick_word(at + 1u) : 0u;
}

uvec2 probe_brick_list(vec3 receiver, out float brick_size, out bool needs_blend, out uint parent_slot,
                       out bool incomplete) {
    brick_size = 16.0;
    incomplete = false;
    uvec4 grid = probe_brick_words[1];
    needs_blend = (grid.w & 1u) != 0u;
    parent_slot = 0xffffffffu;
    uvec4 bounds = probe_brick_words[2];
    vec3 local = floor(receiver * .5) - vec3(ivec3(grid.xyz) * 8);
    if (any(lessThan(local, vec3(0))) || any(greaterThanEqual(local, vec3(bounds.xyz * 8u)))) {
        return uvec2(0);
    }
    uvec3 cell = uvec3(local);
    uvec3 brick = cell / 8u;
    uint address = brick.x + bounds.x * (brick.y + bounds.y * brick.z);
    uvec4 tables = probe_brick_words[3];
    uvec3 fine = cell % 8u;
    uint code = probe_brick_region(bounds.w, address, parent_slot);
    if ((code & 0x40000000u) != 0u) {
        brick_size = 4.0;
        uvec3 quarter = fine / 2u;
        uint index = quarter.x + 4u * (quarter.y + 4u * quarter.z);
        code = probe_brick_word(tables.x + (code & 0x3fffffffu) + index);
        if ((code & 0x40000000u) != 0u) {
            brick_size = 8.0;
            code &= 0x3fffffffu;
        }
    } else if (code == 0u) {
        // Preserve the fine-cell boundary for empty parents in legacy interpolation.
        brick_size = 4.0;
    }
    if ((code & 0x80000000u) != 0u) {
        brick_size = 2.0;
        uvec3 subcell = fine % 2u;
        code = (code & 0x7fffffffu) + subcell.x + 2u * (subcell.y + 2u * subcell.z);
    }
    uint list = tables.y + code * 2u;
    uint length = probe_brick_word(list + 1u);
    needs_blend = needs_blend || (length & 0x80000000u) != 0u;
    incomplete = (length & 0x40000000u) != 0u;
    return uvec2(probe_brick_word(list), min(length & 0x3fffffffu, 48u));
}

uvec2 probe_brick_list(vec3 receiver, out float brick_size, out bool needs_blend, out uint parent_slot) {
    bool incomplete;
    return probe_brick_list(receiver, brick_size, needs_blend, parent_slot, incomplete);
}

uvec2 probe_brick_list(vec3 receiver, out float brick_size, out bool needs_blend) {
    uint ignored_slot;
    return probe_brick_list(receiver, brick_size, needs_blend, ignored_slot);
}

float probe_coverage_row(uint address, uint x, float fraction) {
    vec4 samples = unpackUnorm4x8(probe_brick_word(address));
    return mix(samples[x], samples[x + 1u], fraction);
}

// The parent hash already resolved the coverage tile. All tiles share world-aligned
// four-unit samples, so their trilinear fallback weights agree at shared faces.
float probe_spatial_coverage(vec3 receiver, uint parent_slot) {
    if (parent_slot == 0xffffffffu) return 0.0;
    uvec2 tables = probe_brick_words[5].xy;
    uint reference = probe_brick_word(tables.x + parent_slot);
    if ((reference & 0x80000000u) != 0u) {
        return smoothstep(0.0, 1.0, float(reference & 255u) / 255.0);
    }
    vec3 coordinate = mod(receiver, 16.0) * .25;
    uvec3 base = min(uvec3(coordinate), uvec3(3));
    vec3 fraction = clamp(coordinate - vec3(base), vec3(0), vec3(1));
    uint address = tables.y + reference + 2u * (base.z * 5u + base.y) + base.x / 2u;
    uint x = base.x & 1u;
    float a = mix(probe_coverage_row(address, x, fraction.x),
                  probe_coverage_row(address + 2u, x, fraction.x), fraction.y);
    float b = mix(probe_coverage_row(address + 10u, x, fraction.x),
                  probe_coverage_row(address + 12u, x, fraction.x), fraction.y);
    return smoothstep(0.0, 1.0, mix(a, b, fraction.z));
}

vec4 probe_brick_record(uint records, uint id) {
    return uintBitsToFloat(probe_brick_words[records / 4u + 2u * id]);
}

// Tetrahedral interpolation of the finest cell centres is continuous across cube faces and
// needs at most four lists. A narrow remapped interval keeps interior pixels on one list.
uint probe_brick_blend(vec3 receiver, out uvec4 starts, out uvec4 lengths, out vec4 weights,
                       out uint parent_slot, out float incomplete_weight) {
    float brick_size;
    bool needs_blend;
    bool current_incomplete;
    uvec2 current = probe_brick_list(receiver, brick_size, needs_blend, parent_slot, current_incomplete);
    incomplete_weight = float(current_incomplete);
    starts = uvec4(current.x, 0, 0, 0);
    lengths = uvec4(current.y, 0, 0, 0);
    weights = vec4(1, 0, 0, 0);
    if (!needs_blend) return uint(current.y > 0u);
    vec3 local = mod(receiver, brick_size);
    vec3 edge = min(local, brick_size - local);
    // Every contributing cell centre is in the same leaf away from its boundary.
    if (min(min(edge.x, edge.y), edge.z) >= .375) return uint(current.y > 0u);

    vec3 origin = receiver - local;
    vec3 coordinate = receiver * .5 - .5;
    vec3 base = floor(coordinate);
    vec3 t = smoothstep(vec3(.3125), vec3(.6875), fract(coordinate));
    ivec3 order = ivec3(0, 1, 2);
    if (t[order.x] < t[order.y]) order.xy = order.yx;
    if (t[order.y] < t[order.z]) order.yz = order.zy;
    if (t[order.x] < t[order.y]) order.xy = order.yx;
    vec3 sorted_t = vec3(t[order.x], t[order.y], t[order.z]);
    vec4 factors = vec4(1.0 - sorted_t.x, sorted_t.x - sorted_t.y,
                       sorted_t.y - sorted_t.z, sorted_t.z);
    starts = uvec4(0);
    lengths = uvec4(0);
    weights = vec4(0);
    incomplete_weight = 0.0;
    vec3 node = vec3(0);
    uint count = 0u;
    for (int k = 0; k < 4; ++k) {
        if (factors[k] > 0.0) {
            vec3 centre = (base + node + .5) * 2.0;
            vec3 relative = centre - origin;
            uvec2 list = current;
            bool incomplete = current_incomplete;
            if (any(lessThan(relative, vec3(0))) || any(greaterThanEqual(relative, vec3(brick_size)))) {
                float ignored_size;
                bool ignored_blend;
                uint ignored_slot;
                list = probe_brick_list(centre, ignored_size, ignored_blend, ignored_slot, incomplete);
            }
            incomplete_weight += factors[k] * float(incomplete);
            if (list.y > 0u) {
                uint at = count;
                for (uint i = 0u; i < count; ++i) {
                    if (starts[i] == list.x && lengths[i] == list.y) at = i;
                }
                if (at == count) {
                    starts[at] = list.x;
                    lengths[at] = list.y;
                    ++count;
                }
                weights[at] += factors[k];
            }
        }
        if (k < 3) node[order[k]] = 1.0;
    }
    return count;
}

// Accumulate one capture in sqrt(E). The baked spatial field controls sparse fallback.
void accumulate_brick_probe(
    vec3 p, vec3 n, vec3 receiver, uint id, float membership, uvec4 tables,
    vec2 atlas_extent, vec2 normal_pixel, inout vec3 irradiance, inout float total,
    inout float facing_support, inout float radial_support
) {
    vec4 record = probe_brick_record(tables.w, id);
    vec3 delta = receiver - record.xyz;
    float distance_squared = dot(delta, delta);
    if (distance_squared >= record.w * record.w) return;
    // Share the reciprocal square root between distance and direction, including coincident probes.
    float inverse_distance = inversesqrt(max(distance_squared, 1e-30));
    float distance = distance_squared * inverse_distance;
    float radial = max(0.0, 1.0 - distance / record.w);
    radial_support = max(radial_support, radial);
    float facing = smoothstep(-0.1, 0.0, dot(record.xyz - p, n));
    if (facing <= 0.0) return;
    vec3 direction = delta * inverse_distance;
    float wrap = distance > 1e-6 ? max(0.05, (1.0 - dot(direction, n)) * 0.5) : 1.0;
    wrap *= wrap;
    float weight = radial * radial * facing * wrap * membership;
    uvec4 depth_source = probe_brick_words[tables.w / 4u + 2u * id + 1u];
    uint source = depth_source.w;
    bool authored = (source & 0x40000000u) != 0u;
    bool sparse = (source & 0x80000000u) != 0u;
    uint tile_id = source & 0x3fffffffu;
    // Runtime atlas widths are powers of two, including when extra rows are folded into columns.
    uint tiles_x = uint(probe_tiles_x);
    ivec2 tile = ivec2(tile_id & (tiles_x - 1u), tile_id >> uint(findLSB(tiles_x)));
    // The irradiance lookup does not depend on the depth result. Issue it first so
    // both texture reads can be in flight while visibility is evaluated.
    vec2 uv = (vec2(tile) * (probe_resolution + 2.0) + normal_pixel) / atlas_extent;
    vec3 encoded = max(textureLod(probe_irradiance, uv, 0.0).rgb, vec3(0));
    float visibility_weight = 1.0;
    if (distance > 1e-6) {
        vec2 ranges = uintBitsToFloat(depth_source.xy);
        // Octahedral encoding is invariant to vector length; avoid the direction dependency.
        vec2 moments = probe_depth_sample(tile, delta, atlas_extent);
        visibility_weight = probe_visibility_weight(distance, moments, ranges, sparse);
    }
    // Visibility extends an authored probe beyond the original four-unit support.
    if (authored) {
        float core = max(0.0, 1.0 - distance / min(record.w, 4.0));
        facing_support += mix(core * core * facing * wrap * membership, weight, visibility_weight);
    } else {
        facing_support += weight;
    }
    weight *= visibility_weight;
    irradiance += encoded * encoded * sqrt(encoded) * weight;
    total += weight;
}

// Accumulate in sqrt(E), with the same facing and depth tests as the grid sampler.
bool sample_probe_bricks(
    vec3 p, vec3 n, vec3 receiver, out vec3 irradiance, out float coverage
) {
    irradiance = vec3(0);
    coverage = 0.0;
    uvec4 tables = probe_brick_words[3];
    bool narrow = (probe_brick_word(7u) & 2u) != 0u;
    uvec4 starts, lengths;
    vec4 blend;
    uint parent_slot;
    float incomplete_weight;
    uint active_lists = probe_brick_blend(receiver, starts, lengths, blend, parent_slot, incomplete_weight);
    coverage = probe_spatial_coverage(receiver, parent_slot);
    if (coverage <= 0.0) return false;
    if (active_lists == 0u) {
        coverage *= incomplete_weight;
        return coverage > 0.0;
    }
    vec2 atlas_extent = vec2(textureSize(probe_irradiance, 0));
    vec2 normal_pixel = 1.0 + probe_oct(n) * probe_resolution;
    float total = 0.0, facing_support = 0.0, radial_support = 0.0;
    if (active_lists == 1u) {
        // Complete apron lists need no merge or vector membership tracking.
        for (uint i = 0u; i < lengths.x; ++i) {
            uint id = probe_brick_id(tables.z, starts.x + i, narrow);
            accumulate_brick_probe(p, n, receiver, id, blend.x, tables,
                       atlas_extent, normal_pixel, irradiance, total, facing_support, radial_support);
        }
    } else {
        uvec4 cursor = uvec4(0);
        uvec4 head = uvec4(0xffffffffu);
        for (uint k = 0u; k < active_lists; ++k) {
            head[k] = probe_brick_id(tables.z, starts[k], narrow);
        }
        // Merge the sorted lists. Duplicate probes accumulate membership and are sampled once.
        while (true) {
            uint id = min(min(head.x, head.y), min(head.z, head.w));
            if (id == 0xffffffffu) break;
            bvec4 present = equal(head, uvec4(id));
            float membership = dot(blend, mix(vec4(0), vec4(1), present));
            for (uint k = 0u; k < active_lists; ++k) {
                if (present[k]) {
                    ++cursor[k];
                    head[k] = cursor[k] >= lengths[k] ? 0xffffffffu
                        : probe_brick_id(tables.z, starts[k] + cursor[k], narrow);
                }
            }
            accumulate_brick_probe(p, n, receiver, id, membership, tables,
                            atlas_extent, normal_pixel, irradiance, total, facing_support, radial_support);
        }
    }
    // The coarse coverage lattice can extend past a probe's sphere. Complete lists
    // give exact radial support; pruned lists still rely on the baked coverage.
    coverage = mix(min(coverage, smoothstep(0.0, 1.0, 3.0 * radial_support)), coverage, incomplete_weight);
    if (coverage <= 0.0) return false;
    if (total <= 0.0 || facing_support <= 0.0) {
        return true;
    }
    irradiance /= total;
    float visibility = smoothstep(0.0, .1, total / facing_support);
    irradiance *= irradiance * visibility;
    return true;
}

vec3 probe_brick_debug_colour(vec3 p, vec3 n, vec3 surface_bias) {
    vec3 receiver = p + surface_bias;
    float brick_size;
    bool ignored_blend;
    uvec2 list = probe_brick_list(receiver, brick_size, ignored_blend);
    if (probe_brick_debug == 5) {
        if (list.y == 0u) return vec3(.12);
        vec3 edge = min(mod(receiver, brick_size), brick_size - mod(receiver, brick_size));
        return min(min(edge.x, edge.y), edge.z) < .15 ? vec3(1, .8, 0) : vec3(.12);
    }
    if (probe_brick_debug == 4) return list.y > 16u ? vec3(1, .2, 0) : vec3(.12);
    uint count = list.y;
    if (probe_brick_debug != 1) {
        uvec4 tables = probe_brick_words[3];
        bool narrow = (probe_brick_word(7u) & 2u) != 0u;
        count = 0u;
        for (uint i = 0u; i < list.y; ++i) {
            uint id = probe_brick_id(tables.z, list.x + i, narrow);
            vec4 record = probe_brick_record(tables.w, id);
            count += uint(distance(receiver, record.xyz) < record.w);
        }
    }
    if (count == 0u) {
        vec3 ignored;
        if (probe_brick_debug == 3 && sample_probe_sparse(p, n, surface_bias, ignored)) {
            return vec3(0, .5, 1);
        }
        return vec3(1, 0, 1);
    }
    if (probe_brick_debug == 3) return vec3(0, .8, .3);
    return mix(vec3(0, .5, 1), vec3(1, .2, 0), min(float(count) / 16.0, 1.0));
}

bool sample_probe_irradiance(
    vec3 p, vec3 n, vec3 surface_bias, out vec3 irradiance, out float dense_weight
) {
    if (probe_has_bricks != 0) {
        bool local_valid = sample_probe_bricks(p, n, p + surface_bias, irradiance, dense_weight);
        // A fully supported brick, including a blocked black sample, must keep its local result.
        if (local_valid && dense_weight >= 1.0) {
            return true;
        }
        vec3 sparse;
        if (sample_probe_sparse(p, n, surface_bias, sparse)) {
            irradiance = local_valid ? mix(sparse, irradiance, dense_weight) : sparse;
            return true;
        }
        dense_weight = local_valid ? 1.0 : 0.0;
        return local_valid;
    }
    dense_weight = 0.0;
    return sample_probe_sparse(p, n, surface_bias, irradiance);
}

bool sample_probe_irradiance(vec3 p, vec3 n, vec3 surface_bias, out vec3 irradiance) {
    float dense_weight;
    return sample_probe_irradiance(p, n, surface_bias, irradiance, dense_weight);
}

// Reference/fixture entry point retains the original normal-only bias.
bool sample_probe_irradiance(vec3 p, vec3 n, out vec3 irradiance) {
    return sample_probe_irradiance(p, n, n * 0.02, irradiance);
}

vec3 probe_unit(vec3 v) {
    float squared = dot(v, v);
    vec3 normalized = v * inversesqrt(max(squared, 1e-12));
    return mix(vec3(0.0), normalized, bvec3(squared > 1e-12));
}

vec3 probe_surface_bias(vec3 normal, vec3 toward_camera) {
    return probe_normal_bias * normal + probe_view_bias * probe_unit(toward_camera);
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

// Legacy diffuse has no separate direct light channel.
float probe_fallback_diffuse_shadow(float visibility) {
#ifdef OPENRAC_CLOUD_SHADOWS
    visibility *= cloud_sun_attenuation;
#endif
    return visibility;
}

// How much of the sun a full shadow hides from the game's own light; the rest stands for the
// sky's light in the shade (assumed, tuned by eye on Novalis and Kerwan: more made the picture
// a fifth darker than the game's).
const float kOriginalSunShadowStrength = 0.55;
// The least a full shadow darkens, where the game baked little sun into a colour (Novalis's grass
// under the big trees): else the shadow there all but vanishes.
const float kOriginalSunShadowFloor = 0.3;

// Whether mesh.vert knew the part of the game's colour the sun gave.
bool original_sun_share(vec3 share) {
    return share.x >= 0.0;
}

// What a sun shadow of `visibility` keeps of a colour whose part `share` is sunlight: mostly that
// part is taken (no less than the floor), so ambient and fill light stay as the game lit them.
vec3 sun_shadow_keep(vec3 share, float visibility) {
#ifdef OPENRAC_CLOUD_SHADOWS
    visibility *= cloud_sun_attenuation;
#endif
    vec3 strength = max(share * kOriginalSunShadowStrength, vec3(kOriginalSunShadowFloor));
    return vec3(1.0) - strength * (1.0 - visibility);
}

// Clouds attenuate the visible portion of the sun.
vec3 probe_shadowed_directional(vec3 directional, vec3 cloud_loss, float visibility) {
    return (directional - cloud_loss) * visibility;
}

vec3 probe_shadowed_directional_pair(
    vec3 sun, vec3 fill, vec3 cloud_loss, float sun_visibility,
    float fill_visibility
) {
    return probe_shadowed_directional(sun, cloud_loss, sun_visibility)
           + fill * fill_visibility;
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
                      radiance, cloud_loss, light == 0 ? visibility : fill_visibility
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

// Split the main, fill and local radiance, and report how much of the main light clouds remove.
void probe_direct_parts(
    vec3 p, vec3 n, vec4 selector, out vec3 sun, out vec3 local, out vec3 cloud_loss,
    out vec3 fill
) {
    sun = vec3(0.0);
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
        vec3 correction = light == 0 ? probe_sunlight_scale : vec3(1.0);
        // Authored light colours are byte-scaled and sunlight correction is bounded to 0..4.
        // Keep the multi-light sum and all positions/distances/visibility decisions FP32.
        mp_vec3 contribution = max(mp_vec3(colour.rgb), mp_vec3(0)) * mp_vec3(correction)
            * mp_float(response);
        if (light == 0) {
            sun = vec3(contribution);
#ifdef OPENRAC_CLOUD_SHADOWS
            cloud_loss = sun * (1.0 - cloud_sun_attenuation);
#endif
        } else {
            fill = vec3(contribution);
        }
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
    vec3 sun, local, cloud_loss, fill;
    probe_direct_parts(p, n, selector, sun, local, cloud_loss, fill);
    return probe_shadowed_directional_pair(sun, fill, cloud_loss, visibility, visibility) + local;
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
