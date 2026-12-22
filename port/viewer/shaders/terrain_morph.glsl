// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Authored tfrag refinements. The coarse triangles are the fine mesh with each migrating
// vertex replaced by parent 1, as on the GS. Ease the final collapse so the enhanced
// renderer also interpolates the normals, colours and UVs continuously.
uniform usamplerBuffer terrain_morph_records;
uniform int terrain_morph_first;
uniform int terrain_morph_count;
uniform vec4 terrain_morph_depth;
uniform float terrain_morph_scale;
uniform int tie_morph_first;
uniform int tie_morph_count;
uniform float tie_morph_scale;

struct TerrainVertex {
    vec3 position;
    vec3 normal;
    vec2 uv;
    vec4 colour;
};

int terrain_node_texel(uint node) {
    return (terrain_morph_count + 3) / 4 + int(node) * 4;
}

TerrainVertex terrain_read(int at, uvec4 value, uvec4 links) {
    vec4 attributes = uintBitsToFloat(texelFetch(terrain_morph_records, at + 2));
    return TerrainVertex(uintBitsToFloat(value.xyz), attributes.xyz,
                         vec2(attributes.w, uintBitsToFloat(links.w)),
                         uintBitsToFloat(texelFetch(terrain_morph_records, at + 3)));
}

float terrain_morph_weight(vec3 position, float inverse_span, uint tier) {
    float depth = dot(terrain_morph_depth, vec4(position, 1.0));
    return clamp(depth * inverse_span * terrain_morph_scale - (tier == 1u ? 2.0 : 1.0), 0.0, 1.0);
}

TerrainVertex terrain_blend(TerrainVertex v, TerrainVertex a, TerrainVertex b, float t) {
    // Follow the authored midpoint morph first, then ease onto the exact collapse endpoint.
    float collapse = smoothstep(0.5, 1.0, t);
    float other = 0.5 * (1.0 - collapse);
    float first = 1.0 - other;
    return TerrainVertex(mix(v.position, a.position * first + b.position * other, t),
                         mix(v.normal, a.normal * first + b.normal * other, t),
                         mix(v.uv, a.uv, collapse),
                         mix(v.colour, a.colour * first + b.colour * other, t));
}

TerrainVertex terrain_base(uint node) {
    int at = terrain_node_texel(node);
    return terrain_read(at, texelFetch(terrain_morph_records, at),
                        texelFetch(terrain_morph_records, at + 1));
}

TerrainVertex terrain_value01(uint node) {
    int at = terrain_node_texel(node);
    uvec4 value = texelFetch(terrain_morph_records, at);
    uvec4 links = texelFetch(terrain_morph_records, at + 1);
    TerrainVertex v = terrain_read(at, value, links);
    if (value.w != 1u) return v;
    float t = terrain_morph_weight(v.position, uintBitsToFloat(links.z), 1u);
    if (t == 0.0) return v;
    return terrain_blend(v, terrain_base(links.x), terrain_base(links.y), t);
}

TerrainVertex terrain_morph(TerrainVertex v) {
    int vertex = gl_VertexID - terrain_morph_first;
    if (vertex < 0 || vertex >= terrain_morph_count) return v;
    uint ref = texelFetch(terrain_morph_records, vertex / 4)[vertex & 3];
    if (ref == 0u) return v;
    int at = terrain_node_texel(ref - 1u);
    uint tier = texelFetch(terrain_morph_records, at).w;
    uvec4 links = texelFetch(terrain_morph_records, at + 1);
    float t = terrain_morph_weight(v.position, uintBitsToFloat(links.z), tier);
    if (t == 0.0) return v;
    if (tier == 1u) return terrain_blend(v, terrain_base(links.x), terrain_base(links.y), t);
    return terrain_blend(v, terrain_value01(links.x), terrain_value01(links.y), t);
}

vec3 terrain_morph_position(vec3 position) {
    return terrain_morph(TerrainVertex(position, vec3(0), vec2(0), vec4(0))).position;
}

// A tie's migrating vertices store the original game's displacement and two light slots.
// Every vertex of an instance uses the same depth of its class centre.
float tie_morph_vertex(inout vec3 position, inout vec3 normal, mat4 model, out uvec2 slots) {
    slots = uvec2(0);
    int vertex = gl_VertexID - tie_morph_first;
    if (vertex < 0 || vertex >= tie_morph_count) return 0.0;
    uint ref = texelFetch(terrain_morph_records, vertex / 4)[vertex & 3];
    if (ref == 0u) return 0.0;
    int at = (tie_morph_count + 3) / 4 + int(ref - 1u) * 5;
    vec4 centre = uintBitsToFloat(texelFetch(terrain_morph_records, at));
    vec4 first = uintBitsToFloat(texelFetch(terrain_morph_records, at + 1));
    float depth = dot(terrain_morph_depth, model * vec4(centre.xyz, 1.0)) * tie_morph_scale;
    if (depth <= centre.w) return 0.0;
    bool second = depth >= first.w;
    vec4 displacement = second ? uintBitsToFloat(texelFetch(terrain_morph_records, at + 3)) : first;
    float start = second ? first.w : centre.w;
    if (depth >= displacement.w) return 0.0;
    uvec4 attributes = texelFetch(terrain_morph_records, at + (second ? 4 : 2));
    if ((attributes.w & 4096u) == 0u) return 0.0;
    float t = clamp((depth - start) / (displacement.w - start), 0.0, 1.0);
    position += displacement.xyz * t;
    vec3 target_normal = uintBitsToFloat(attributes.xyz);
    if (dot(target_normal, target_normal) > 1e-8) normal = mix(normal, target_normal, t);
    slots = uvec2(attributes.w & 63u, (attributes.w >> 6u) & 63u);
    return t;
}
