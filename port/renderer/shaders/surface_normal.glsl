// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared view-space smooth normals, written by the depth/normal prepass.
#if !defined(OPENRAC_SURFACE_NORMALS) || OPENRAC_SURFACE_NORMALS
uniform sampler2D surface_normals;
#ifndef OPENRAC_SURFACE_NORMALS
uniform int surface_normals_enabled;
#endif
#endif

vec3 smooth_normal_at(ivec2 pixel, vec3 toward_eye) {
    vec3 normal = vec3(0, 0, 1);
#if !defined(OPENRAC_SURFACE_NORMALS) || OPENRAC_SURFACE_NORMALS
#ifndef OPENRAC_SURFACE_NORMALS
    if (surface_normals_enabled != 0) {
#endif
        vec4 encoded = texelFetch(surface_normals, pixel, 0);
        // Normalisation cancels coverage scaling, including on resolved normals.
        vec3 candidate = encoded.rgb * 2.0 - encoded.a;
        float squared = dot(candidate, candidate);
        // Uncovered or invalid input uses a neutral view-space normal.
        if (encoded.a > 0.0 && squared > 1e-6 * encoded.a * encoded.a) {
            normal = candidate * inversesqrt(squared);
        }
#ifndef OPENRAC_SURFACE_NORMALS
    }
#endif
#endif
    return dot(normal, toward_eye) < 0.0 ? -normal : normal;
}
