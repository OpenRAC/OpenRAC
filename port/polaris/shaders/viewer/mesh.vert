#version 410 core
invariant gl_Position;
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Extracted level geometry, instanced: one matrix per placed object, in the
// game's axes (Z up). The projection has reversed depth.
//
// A live moby is skinned first: its vertex is the weighted sum of its joints'
// matrices from the moby's joint palette (F_j = P_j S_j, as the game's
// MobyAnimEval builds it), applied to the bind-pose vertex. The palettes are
// a float texture, four texels (the matrix's columns) per joint; `palette` is
// the instance's first matrix, -1 for an object drawn as stored.
//
// A lit tie (`lights` >= 0) colours each vertex with its instance's colour for
// the vertex's light slot, from the light texture: what LightTies computed.

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec4 colour;
layout(location = 4) in mat4 model;  // locations 4 to 7
layout(location = 8) in vec4 tint;
#if !defined(OPENRAC_STATIC_COLOUR) || defined(OPENRAC_HERO_WETNESS)
layout(location = 9) in float palette;
#endif
#ifndef OPENRAC_STATIC_COLOUR
layout(location = 10) in uvec4 joints;
layout(location = 11) in vec4 weights;
#endif
layout(location = 12) in float light_slot;
layout(location = 13) in float lights;
#if !defined(OPENRAC_STATIC_COLOUR)
layout(location = 14) in vec4
    moby_light;  // set 0, set 1, cross-fade; -1 authored light, 1 world, 2 UI
#endif
#if !defined(OPENRAC_STATIC_COLOUR)
layout(location = 15) in vec4 moby_ambient;  // ambient RGB / 128; w: 1 + glow RGB (mode 0x10), else 0
#endif

uniform mat4 view_projection;
#if !defined(OPENRAC_STATIC_COLOUR)
// A moby class's texture scroll (the game moves its class's ST data each tick), in UV units.
uniform vec2 class_uv_scroll;
uniform float picture_scale;  // the game's 4:3 picture's width as a part of the target's (1: all of it)
#endif
uniform mat4 view;
// The game's fog line (LevelScene::set_fog): F = depth x slope + offset, clamped to [z, w].
uniform vec4 fog_params;
#ifndef OPENRAC_STATIC_COLOUR
uniform int skinning;
uniform sampler2D palette_texture;
#endif
uniform sampler2D light_texture;
#if !defined(OPENRAC_STATIC_COLOUR) || defined(OPENRAC_ENHANCED_RENDERING)
// The level's 16 directional sets: colour A (w = back factor), direction A, colour B, direction B.
uniform vec4 light_sets[64];
#endif
#if !defined(OPENRAC_STATIC_COLOUR)
// A point-lit moby's third light (LevelScene::set_moby_point_lights): colour, then the direction
// from the lights to it, for the record moby_light.x / 256 - 1 names. Going Commando's moby
// program gives it no back light.
uniform vec4 moby_point_lights[64];
#endif

// MobyProc's scaling of a cross-faded light direction by VRSQRT of its squared length. A zero
// direction (a light set with no lights, as the page menus' set 14 is until a menu fills it) stays
// zero: the VU's reciprocal root of 0 is its largest float, and 0 times it is 0 on the console.
// GLSL's normalize gives NaN there, and min(NaN, 2) lit the whole moby at the clamp.
vec3 vu_unit(vec3 v) {
    float d = dot(v, v);
    return d > 0.0 ? v * inversesqrt(d) : vec3(0.0);
}
// The game's eight point lights as it holds them (colour, falloff; position, reach), added to the
// world's colours by point_lit: 0 none, 1 Going Commando's terrain, 2 Ratchet & Clank's terrain,
// 3 a Ratchet & Clank tie or shrub (polaris/features/scene/point_light_rules.h). point_lit_centre is the drawn
// class's centre in its own space, where LightTies and LightShrubs merge the lights.
// openrac_mode: point_lit metal_pass probe_mode probe_receiver sun_shadow_enabled
// openrac_mode: hero_shadow_enabled hero_wetness_enabled
uniform int point_lit;
uniform vec4 world_point_lights[16];
uniform vec3 point_lit_centre;
// The metal ("shine") pass (MobyProc's metal packets): texture coordinates from the view-space
// normal, a sphere map of the level's chrome or glass picture, the vertex colour 0x70 and the
// alpha the moby's distance gives (ReRAC moby_skinning_lighting.md 6 and 9).
uniform int metal_pass;
uniform int object_thin_glass;
// 1: clip-space z goes to the window as it is (polaris/core/precise_depth.h), 0: GL's (z + w) / 2.
uniform int clip_zero_to_one;
uniform int probe_mode;
uniform int probe_receiver;
uniform int sun_shadow_enabled;
uniform int hero_shadow_enabled;

#ifdef OPENRAC_HERO_WETNESS
layout(std430,binding=9) readonly buffer HeroWetness { float hero_wetness[]; };
uniform int hero_wetness_enabled;
uniform int hero_wetness_first, hero_wetness_count, hero_wetness_palette;
out float v_hero_wetness;
#endif

#ifdef OPENRAC_HERO_FUR
flat out int v_hero_fur;
#endif

out vec2 v_uv;
out vec4 v_colour;
out vec3 v_normal;
out vec3 v_world_position;
out vec4 v_probe_multiplier;
flat out int v_lit;
#if !defined(OPENRAC_STATIC_COLOUR)
flat out vec4 v_probe_selector;
flat out int v_glow;  // a glow packet's vertex drawn in the moby's glow colour
// A mod's render-only material on a live moby (OPENRAC_MOBY_MATERIAL_*: 2 platinum, 3 obsidian, 4 energy),
// for mesh.frag, and the instance's tint, which holds the mod's rgb: obsidian's glow colour.
flat out int v_mod_material;
flat out vec3 v_mod_rgb;
// openrac_mode: moby_no_script_emission
uniform int moby_no_script_emission;
out vec3 v_script_emission;
flat out vec3 v_probe_ambient;
#endif
#ifdef OPENRAC_ENHANCED_RENDERING
// The part of the vertex colour the sun's light (light A of its set) gave, for the sun shadow over
// the game's own light; x below 0 when unknown.
out vec3 v_key_share;
#endif
out vec3 v_emission_colour;
// GS F / 255, interpolated in screen space as the GS does: F times the clip w and w, both
// interpolated perspective-correctly, whose ratio mesh.frag takes. A noperspective F gave NaN
// where a triangle crossed the near plane (Mesa, lavapipe): black wedges at the screen's edges
// when the camera stood by a wall.
out vec2 v_fog_w;

const int kPaletteWidth = 1024;
const int kLightWidth = 1024;

#ifndef OPENRAC_STATIC_COLOUR
mat4 joint_matrix(int index) {
    int texel = 4 * index;
    ivec2 at = ivec2(texel % kPaletteWidth, texel / kPaletteWidth);
    return mat4(
        texelFetch(palette_texture, at, 0),
        texelFetch(palette_texture, at + ivec2(1, 0), 0),
        texelFetch(palette_texture, at + ivec2(2, 0), 0),
        texelFetch(palette_texture, at + ivec2(3, 0), 0)
    );
}
#endif

// Ratchet & Clank's LightTies and LightShrubs third light: the point lights reaching the
// instance's `centre` merge into one (colour and back factor times 1 - d/r each, the unit
// directions summed, made unit when two or more), added to the lit `slot` on the normal `nw` with
// the leaky back clamp, the sum clamped at 243 (assets/geometry/lighting.cpp merge_point_lights).
vec3 merged_point_light(vec3 slot, vec3 centre, vec3 nw) {
    vec4 merged = vec4(0.0);
    vec3 away = vec3(0.0);
    int reached = 0;
    for (int i = 0; i < 8; ++i) {
        vec4 c = world_point_lights[2 * i];
        vec4 q = world_point_lights[2 * i + 1];
        vec3 d = centre - q.xyz;
        float dist = length(d);
        if (q.w <= 0.0 || dist >= q.w) {
            continue;
        }
        away += dist > 0.0 ? d / dist : vec3(0.0);
        merged += c * (1.0 - dist / q.w);
        ++reached;
    }
    if (reached == 0) {
        return slot;
    }
    vec3 dp = reached > 1 ? vu_unit(away) : away;
    float f = dot(-dp, nw);
    f = max(f, merged.w * f);
    return min(slot + merged.rgb * f, vec3(243.0 / 128.0));
}

#ifdef OPENRAC_ENHANCED_RENDERING
// The part `key` of a vertex's `lit` colour, both 0x80 = 1.0: what a shadow takes from it.
vec3 key_light_share(vec3 key, vec3 lit) {
    return clamp(key / max(lit, vec3(1.0 / 128.0)), 0.0, 1.0);
}

// Light A of light set 0 (the sun, as the probe bake takes it) on the world normal `nw`, with the
// leaky back clamp the game's world lighting uses (LightTfrags, LightTies).
vec3 world_key_light(vec3 nw) {
    vec4 c = light_sets[0];
    float f = dot(-light_sets[1].xyz, nw);
    return c.rgb * max(f, -abs(c.w) * f);
}
#endif

void main() {
    vec4 p = vec4(position, 1.0);
    vec3 n = normal;
    vec2 vertex_uv = uv;
    vec4 vertex_colour = colour;
#ifdef OPENRAC_TERRAIN_MORPH
    TerrainVertex morphed = terrain_morph(TerrainVertex(p.xyz, n, vertex_uv, vertex_colour));
    p.xyz = morphed.position;
    n = morphed.normal;
    vertex_uv = morphed.uv;
    vertex_colour = morphed.colour;
    uvec2 tie_slots;
    float tie_weight = tie_morph_vertex(p.xyz, n, model, tie_slots);
#endif
#if !defined(OPENRAC_STATIC_COLOUR)
    // A live moby's `lights` is -1 - (its shine distance + 512 x a mod's material), the distance a
    // byte (scene::pack_moby_lights); a lit tie's is 0 or more and has neither.
    float moby_code = lights < -0.5 ? -lights - 1.0 : 0.0;
    float mod_material = floor(moby_code / 512.0 + 0.001);
    float shine_distance = moby_code - 512.0 * mod_material;
    v_mod_material = int(mod_material + 0.5);
    v_mod_rgb = tint.rgb;
#endif

#ifdef OPENRAC_HERO_FUR
    if (hero_fur_shell_enabled != 0 && hero_fur_shell > 0.) {
        // Displace bind-pose vertices before skinning, so every shell follows the same joints.
        int shell_receiver = hero_fur_receiver(gl_VertexID, palette, moby_light.w);
        float shell_wetness = 0.;
#ifdef OPENRAC_HERO_WETNESS
        int shell_wet_index = gl_VertexID - hero_wetness_first;
        if (hero_wetness_enabled != 0 && int(palette + .5) == hero_wetness_palette
            && shell_wet_index >= 0 && shell_wet_index < hero_wetness_count) {
            shell_wetness = hero_wetness[shell_wet_index];
        }
#endif
        if (shell_receiver != 0 && dot(normal, normal) > 1e-12) {
            p.xyz += normalize(normal) * fur_shell_extent(shell_wetness);
        }
    }
#endif
#ifndef OPENRAC_STATIC_COLOUR
    float total = weights.x + weights.y + weights.z + weights.w;
    if (skinning != 0 && palette >= 0.0 && total > 0.0) {
        int base = int(palette + 0.5);
        // Most retail vertices use one joint. Skip palette reads for unused influences.
        mat4 skin = weights.x * joint_matrix(base + int(joints.x));
        if (weights.y != 0.0) skin += weights.y * joint_matrix(base + int(joints.y));
        if (weights.z != 0.0) skin += weights.z * joint_matrix(base + int(joints.z));
        if (weights.w != 0.0) skin += weights.w * joint_matrix(base + int(joints.w));
        p = vec4((skin * p).xyz, 1.0);
        n = mat3(skin) * n;
    }
#endif
    vec4 world = model * p;
#ifdef OPENRAC_WATER_FLOAT
    mat4 water_pose = water_float_pose(model[3].xyz);
    world = water_pose * world;
#endif
    mat3 normal_model = mat3(model);
#ifdef OPENRAC_WATER_FLOAT
    normal_model = mat3(water_pose) * normal_model;
#endif
    v_world_position = world.xyz;
#ifdef OPENRAC_HERO_FUR
    v_hero_fur = hero_fur_receiver(gl_VertexID, palette, moby_light.w);
#endif
#ifdef OPENRAC_HERO_WETNESS
    int wet_index=gl_VertexID-hero_wetness_first;
    bool wet_receiver=hero_wetness_enabled!=0 && palette>=0. && int(palette+.5)==hero_wetness_palette
        && moby_light.w<1.5 && wet_index>=0 && wet_index<hero_wetness_count;
    v_hero_wetness=wet_receiver?hero_wetness[wet_index]:-1.;
#endif
    // Terrain COLOR_0 is already lit. Mobys' COLOR_0 is their authored
    // multiplier. Keep alpha and the original colour path for fallback.
    v_probe_multiplier = (probe_receiver == 1 ? vec4(1.0, 1.0, 1.0, vertex_colour.a) : vertex_colour) * tint;
#if !defined(OPENRAC_STATIC_COLOUR)
    v_probe_selector = moby_light;
    // Original ambient colour for reflective materials in the original lighting mode.
    v_probe_ambient = moby_ambient.rgb;
    v_script_emission = moby_no_script_emission == 0 && moby_light.w < -0.5
        ? vertex_colour.rgb * tint.rgb * moby_ambient.rgb : vec3(0.0);
#endif
    v_emission_colour = vertex_colour.rgb * tint.rgb;
    gl_Position = view_projection * world;
#if defined(OPENRAC_STATIC_COLOUR)
    gl_ClipDistance[0] = 1.0;
    gl_ClipDistance[1] = 1.0;
#else
    // A moby of the 2D layer (a page menu's frame object, moby_light.w = 2) on a target wider than
    // the game's picture: cut at the picture's sides, where the television's edge cut it.
    bool in_picture = moby_light.w > 1.5 && picture_scale < 1.0;
    gl_ClipDistance[0] = in_picture ? picture_scale * gl_Position.w - gl_Position.x : 1.0;
    gl_ClipDistance[1] = in_picture ? picture_scale * gl_Position.w + gl_Position.x : 1.0;
#endif
    // Camera depth in the game's raw units (game units x 1024); the view looks down -Z.
    float depth = -(view * world).z * 1024.0;
    float fog = trunc(clamp(depth * fog_params.x + fog_params.y, fog_params.z, fog_params.w)) / 255.0;
    v_fog_w = vec2(fog, 1.0) * gl_Position.w;
#if defined(OPENRAC_STATIC_COLOUR)
    v_uv = vertex_uv;
#else
    v_uv = vertex_uv + class_uv_scroll;
#endif
    // A Going Commando tie's second pass (slot -3; mobys' glow is -2): a reflection, its texture
    // coordinates from the normal in camera space (TieProc, Hrugis Cloud's 0x3836E8: 0.48 e.xy +
    // 0.5, y down).
    if (light_slot < -2.5) {
        vec3 e = normalize(mat3(view) * (normal_model * n));
        v_uv = vec2(0.5 + 0.48 * e.x, 0.5 - 0.48 * e.y);
    }
    v_colour = vertex_colour * tint;
    v_lit = 0;
#if !defined(OPENRAC_STATIC_COLOUR)
    v_glow = 0;
#endif
#ifdef OPENRAC_ENHANCED_RENDERING
    vec3 moby_key_share = vec3(-1.0);
#endif
    // A lit tie's vertex takes its instance's colour for its light slot, as VU1 does
    // (0x80 = 1.0 under the GS's MODULATE).
    if (lights >= 0.0 && light_slot >= 0.0) {
        int texel = int(lights + 0.5) + int(light_slot + 0.5);
        vec4 slot = texelFetch(light_texture, ivec2(texel % kLightWidth, texel / kLightWidth), 0)
                  * (255.0 / 128.0);
#ifdef OPENRAC_TERRAIN_MORPH
        if (tie_weight > 0.0) {
            ivec2 other = ivec2(tie_slots) + int(lights + 0.5);
            vec4 a = texelFetch(light_texture, ivec2(other.x % kLightWidth, other.x / kLightWidth), 0);
            vec4 b = texelFetch(light_texture, ivec2(other.y % kLightWidth, other.y / kLightWidth), 0);
            slot = mix(slot, (a + b) * (255.0 / 256.0), tie_weight);
        }
#endif
        if (point_lit == 3) {
            vec3 centre = (model * vec4(point_lit_centre, 1.0)).xyz;
            slot.rgb = merged_point_light(slot.rgb, centre, normalize(normal_model * n));
        }
        v_colour = slot * tint;
        // Explicit static emission uses the same authored instance colour as the original surface.
        v_emission_colour = v_colour.rgb;
        v_lit = 1;
    }
    // Ratchet & Clank's terrain (LightTfrags): each point light in reach adds colour x
    // N.(L - P)/d x (1 - d/r), with the light's w as the leaky back factor, to the colour the
    // level lit, clamped at 255 (0x80 = 1.0; tfrag_lighting.cpp light_tfrag_point).
    if (point_lit == 2) {
        vec3 nw = normalize(normal_model * n);
        vec3 lit = vertex_colour.rgb;
        for (int i = 0; i < 8; ++i) {
            vec4 c = world_point_lights[2 * i];
            vec4 q = world_point_lights[2 * i + 1];
            vec3 d = q.xyz - world.xyz;
            float dist = length(d);
            if (q.w <= 0.0 || dist > q.w || dist <= 0.0) {
                continue;
            }
            float f = dot(nw, d) / dist * (1.0 - dist / q.w);
            lit = min(lit + c.rgb * max(f, f * c.w), vec3(255.0 / 128.0));
        }
        v_colour = vec4(lit, vertex_colour.a) * tint;
    }
    // Going Commando's terrain (PatchTfragVertexLighting, 0x2F0468): each point light in reach
    // adds colour x (1 - d/r) x max(N.(L - P)/d + 1 - d/r, 0) to the colour the level lit, the
    // sum clamped at 255 (0x80 = 1.0). A light with x and y both 0 is free, as MobyProc reads it.
    if (point_lit == 1) {
        vec3 nw = normalize(normal_model * n);
        vec3 lit = vertex_colour.rgb;
        for (int i = 0; i < 8; ++i) {
            vec4 c = world_point_lights[2 * i];
            vec4 q = world_point_lights[2 * i + 1];
            if (q.w <= 0.0 || (q.x == 0.0 && q.y == 0.0)) {
                continue;
            }
            vec3 d = q.xyz - world.xyz;
            float dist = length(d);
            float fall = 1.0 - dist / q.w;
            if (fall > 0.0) {
                lit += max(c.rgb, vec3(0.0)) * fall * max(dot(nw, d) / max(dist, 1.0e-4) + fall, 0.0);
            }
        }
        v_colour = vec4(min(lit, vec3(255.0 / 128.0)), vertex_colour.a) * tint;
    }
#if !defined(OPENRAC_STATIC_COLOUR)
    // A live moby, lit as MobyProc and its VU0 pass light it: its set's two directional
    // lights (or two sets cross-faded) on the skinned normal, with the leaky back clamp
    // max(d, -|K| d), plus its ambient colour, times the vertex's multiplier (all 0x80 = 1.0).
    if (abs(moby_light.w) > 0.5) {
        int s0 = (int(moby_light.x + 0.5) & 15) * 4;
        int s1 = (int(moby_light.y + 0.5) & 15) * 4;
        float t = moby_light.z;
        vec4 ca = light_sets[s0], cb = light_sets[s0 + 2];
        vec3 da = light_sets[s0 + 1].xyz, db = light_sets[s0 + 3].xyz;
        if (t > 0.0) {
            ca = mix(ca, light_sets[s1], t);
            cb = mix(cb, light_sets[s1 + 2], t);
            da = vu_unit(mix(da, light_sets[s1 + 1].xyz, t));
            db = vu_unit(mix(db, light_sets[s1 + 3].xyz, t));
        }
        vec3 nw = normalize(normal_model * n);
        float fa = dot(-da, nw);
        float fb = dot(-db, nw);
        fa = max(fa, -abs(ca.w) * fa);
        fb = max(fb, -abs(cb.w) * fb);
        vec3 lit = moby_ambient.rgb + ca.rgb * fa + cb.rgb * fb;
        int point = (int(moby_light.x + 0.5) >> 8) - 1;
        if (point >= 0 && point < 32) {
            vec3 dp = moby_point_lights[2 * point + 1].xyz;
            lit += moby_point_lights[2 * point].rgb * max(dot(-dp, nw), 0.0);
        }
        v_colour = vec4(min(lit * vertex_colour.rgb, vec3(255.0 / 128.0)), vertex_colour.a) * tint;
#ifdef OPENRAC_ENHANCED_RENDERING
        // The moby's own light A is its sun: the multiplier and the tint scale both parts alike.
        moby_key_share = key_light_share(ca.rgb * fa, lit);
#endif
        // A glow packet's vertex (slot -2) of a moby whose mode has 0x10: its glow RGB, unlit,
        // with no multiplier (MobyProc's glow list overwrites the lit colours).
        if (light_slot < -1.5 && moby_ambient.w > 0.5) {
            // w holds an exact integer: round it before taking the 1 off. Rounding w - 1 + 0.5
            // instead is not exact near 2^24 (a white glow came out as 0x1000000: black on Vulkan).
            int glow = int(round(moby_ambient.w)) - 1;
            v_colour = vec4(float(glow & 255), float((glow >> 8) & 255), float((glow >> 16) & 255), 128.0)
                     / 128.0 * tint;
            v_glow = 1;
        }
        v_lit = 1;
    }
#endif
    v_normal = normal_model * n;
#ifdef OPENRAC_ENHANCED_RENDERING
    if ((probe_mode != 0 || sun_shadow_enabled != 0 || hero_shadow_enabled != 0)
        && probe_receiver != 0) {
        v_normal = transpose(inverse(normal_model)) * n;
    }
    v_key_share = moby_key_share;
    // Only the game's own light under a sun shadow needs the share (the Classic preset).
    if (probe_mode == 0 && sun_shadow_enabled != 0
#ifndef OPENRAC_STATIC_COLOUR
        && abs(moby_light.w) <= 0.5
#endif
    ) {
        // The world's colours were lit with light set 0's sun; the tint scales both parts alike.
        vec3 nw = normalize(normal_model * n);
        v_key_share = key_light_share(world_key_light(nw) * tint.rgb, v_colour.rgb);
    }
#endif
#ifndef OPENRAC_COLOUR_SPECIALISED
    if (metal_pass != 0) {
        // A separate pane uses its actual depth and only the instance's fade.
        if (object_thin_glass != 0) {
            v_colour = vec4(1.0, 1.0, 1.0, tint.a);
            return;
        }
        // st = (e.xy + 1) / 2, e the normal in camera space (x right, y down: t grows downward).
        vec3 e = normalize(mat3(view) * normalize(normal_model * n));
        v_uv = vec2(e.x * 0.5 + 0.5, 0.5 - e.y * 0.5);
        // The shine alpha: MobyProc's gate min(((distance << 10) - depth) >> 7, 0x80), depth in raw
        // units: full up to 16 game units nearer than the moby's shine distance (+0x73, 0x18 unless the
        // class changes it; the frontend passes it in lights, above), none past it.
        float reach = shine_distance > 0.5 ? shine_distance : 24.0;
        float centre = -(view * model[3]).z;
        float shine = clamp((reach - centre) / 16.0, 0.0, 1.0);
        // The game's own light on the surface, for an HDR frame's metal (mesh.frag, metal_gain).
        if (probe_mode == 0) {
            v_emission_colour = v_colour.rgb;
        }
        v_colour = vec4(vec3(112.0 / 128.0), shine);
        // MobyProc's pull toward the camera (GS Z + 1000 Q): a little nearer, so the shine is not
        // lost to the moby's own surface under it (reversed depth: larger is nearer). 0.5e-4 of the
        // window either way: GL's form halves the clip-space z it is given, precise depth does not.
        gl_Position.z += (clip_zero_to_one != 0 ? 0.5e-4 : 1.0e-4) * gl_Position.w;
        v_lit = 1;
        v_glow = 0;
    }
#endif
}
