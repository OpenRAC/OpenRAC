// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
uniform sampler2D tex_T0;
uniform mat4 projection;
uniform int evaluation_scale;
const float pi = 3.14159265359;

float depth_at(ivec2 p) {
    return texelFetch(tex_T0, clamp(p, ivec2(0), textureSize(tex_T0, 0) - 1), 0).r;
}

vec3 position_at(ivec2 pixel, float depth) {
    vec2 ndc = (vec2(pixel) + 0.5) / vec2(textureSize(tex_T0, 0)) * 2.0 - 1.0;
    float distance = projection[3][2] / (depth * 2.0 - 1.0 + projection[2][2]);
    return vec3(
               (ndc + vec2(projection[2][0], projection[2][1]))
                   / vec2(projection[0][0], projection[1][1]),
               -1.0
           )
           * distance;
}

// One screen axis's step along the face at `pixel`: the neighbour nearer in depth is on that face.
vec3 face_edge(ivec2 pixel, ivec2 step, vec3 centre) {
    ivec2 ahead = pixel + step, behind = pixel - step;
    float ahead_depth = any(greaterThanEqual(ahead, textureSize(tex_T0, 0))) ? 0.0 : depth_at(ahead);
    float behind_depth = any(lessThan(behind, ivec2(0))) ? 0.0 : depth_at(behind);
    vec3 forward = position_at(ahead, ahead_depth) - centre;
    vec3 back = centre - position_at(behind, behind_depth);
    // Sky and the picture's edge have no surface to step to.
    if (behind_depth <= 0.0) {
        return ahead_depth > 0.0 ? forward : vec3(0);
    }
    return ahead_depth > 0.0 && abs(forward.z) < abs(back.z) ? forward : back;
}

// The view-space face normal from depth alone, for a frame without the normal prepass.
vec3 face_normal_at(ivec2 pixel, vec3 centre) {
    vec3 normal = cross(face_edge(pixel, ivec2(1, 0), centre), face_edge(pixel, ivec2(0, 1), centre));
    float size = length(normal);
    // A pixel with no neighbours on its face has no normal and takes no AO.
    if (size <= 0.0) {
        return vec3(0);
    }
    normal /= size;
    return dot(normal, centre) > 0.0 ? -normal : normal;
}

ivec2 source_pixel(ivec2 cell, out int selected) {
#if defined(OPENRAC_GTAO_SCALE) && OPENRAC_GTAO_SCALE == 1
    selected = 0;
    return cell;
#else
#ifndef OPENRAC_GTAO_SCALE
    if (evaluation_scale == 1) {
        selected = 0;
        return cell;
    }
#endif
    ivec2 extent = textureSize(tex_T0, 0);
    ivec2 result = min(cell * 2, extent - 1);
    float nearest = -1.0;
    selected = 0;
    for (int i = 0; i < 4; ++i) {
        ivec2 p = cell * 2 + ivec2(i & 1, i >> 1);
        if (any(greaterThanEqual(p, extent))) {
            continue;
        }
        float d = depth_at(p);
        if (d > nearest) {
            nearest = d;
            result = p;
            selected = i;
        }
    }
    return result;
#endif
}

vec2 encode_normal(vec3 value) {
    mp_vec3 n=mp_vec3(value);
    n/=abs(n.x)+abs(n.y)+abs(n.z);
    mp_vec2 folded=(mp_vec2(1)-abs(n.yx))*mix(mp_vec2(-1),mp_vec2(1),greaterThanEqual(n.xy,mp_vec2(0)));
    return vec2((n.z<mp_float(0)?folded:n.xy)*mp_float(.5)+mp_float(.5));
}
vec3 decode_normal(vec2 encoded) {
    mp_vec2 xy=mp_vec2(encoded)*mp_float(2)-mp_float(1);
    mp_vec3 n=mp_vec3(xy,mp_float(1)-abs(xy.x)-abs(xy.y));
    mp_float t=clamp(-n.z,mp_float(0),mp_float(1));
    n.xy+=mix(mp_vec2(t),mp_vec2(-t),greaterThanEqual(n.xy,mp_vec2(0)));
    return vec3(normalize(n));
}
