/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere-in-view test of level 39: hand-written VU0 assembly, written from what
 * the routine does, in hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* The view's clip vectors: field of view, aspect scale, clip scale, clip distances (near in y, far
 * limit of the unclipped range in x, both in 1/1024). */
extern vu0_v4 D_L39_0025D980[4];

/* The routine reads signs as bits: -0.0 counts as negative. */
static s32 below(f32 f) {
    union {
        f32 f;
        s32 i;
    } v;

    v.f = f;
    return v.i < 0;
}

/* sphere is a centre and, in w, a radius; view is three matrix rows and, at +0x30, the eye. Writes
 * the centre's depth to depth. Returns -1 when the sphere is out of view (also beyond far), 0 when
 * it crosses a clip plane, 1 when it is wholly inside. */
s32 func_L39_00591760(void *sphere, void *view, void *depth, f32 far) {
    const vu0_v4 *rows = (const vu0_v4 *)((u32)view & ~15u);
    vu0_v4 p = *(const vu0_v4 *)((u32)sphere & ~15u);
    vu0_v4 eye = rows[3];
    vu0_v4 m0 = rows[0];
    vu0_v4 m1 = rows[1];
    vu0_v4 m2 = rows[2];
    vu0_v4 fov = D_L39_0025D980[0];
    vu0_v4 aspect = D_L39_0025D980[1];
    vu0_v4 scale = D_L39_0025D980[2];
    vu0_v4 distances = D_L39_0025D980[3];
    f32 dx = p.x - eye.x;
    f32 dy = p.y - eye.y;
    f32 dz = p.z - eye.z;
    f32 x = m0.x * dx + m1.x * dy + m2.x * dz;
    f32 y = m0.y * dx + m1.y * dy + m2.y * dz;
    f32 z = m0.z * dx + m1.z * dy + m2.z * dz;
    f32 farther = (0.0f + p.w) + z; /* the depths of the sphere's two ends */
    f32 nearer = (0.0f - p.w) + z;
    f32 grown_x = scale.x * p.w;
    f32 grown_y = scale.y * p.w;
    f32 limit_x = fov.x * z;
    f32 limit_y = fov.y * z;
    f32 ax = __builtin_fabsf(x);
    f32 ay = __builtin_fabsf(y);

    *(f32 *)depth = z;

    /* Behind the eye, beyond far, or wholly outside a side. */
    if (!below(0.0f - farther) || below(far - nearer) || below(limit_x - (ax - grown_x)) ||
        below(limit_y - (ay - grown_y))) {
        return -1;
    }

    /* Across the near or far distance, or a side of the guard region. */
    if (!below(farther - distances.x * 0.0009765625f) || below(nearer - distances.y * 0.0009765625f) ||
        below(limit_x * aspect.x - (ax + grown_x * scale.z)) ||
        below(limit_y * aspect.y - (ay + grown_y * scale.z))) {
        return 0;
    }

    return 1;
}
