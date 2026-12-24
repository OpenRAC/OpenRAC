/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's bsphere_check of level 1: hand-written VU0 assembly, with the sphere test at
 * 0x40F5F0 that it calls (level 1's copy of func_0038DC20) done here. In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* The level's view: the rotation's rows, the camera position (w: a scale) and the frustum's slopes
 * and planes. */
typedef struct {
    vu0_v4 row0, row1, row2, camera, slope, outer, side, planes;
} View;

extern View D_L01_001E7800;

/* The test reads signs as bits: -0.0 counts as negative. */
static s32 below(f32 f) {
    union {
        f32 f;
        s32 i;
    } v;

    v.f = f;
    return v.i < 0;
}

/* Tests the sphere (centre and w) of depth radius `radius` against the view: -1 outside, 0 across
 * an edge, 1 inside. Writes to fade, from 0 to 128, how far the near end of the sphere is inside
 * that radius (128 units of the view's scale to a step), 0 for one outside. */
s32 func_L01_0040F6E8(void *sphere, s32 *fade, f32 radius) {
    const View *view = &D_L01_001E7800;
    vu0_v4 p = *(const vu0_v4 *)((u32)sphere & ~15u);
    vu0_v4 camera = view->camera;
    f32 scale = camera.w;
    f32 sx = p.x * scale;
    f32 sy = p.y * scale;
    f32 sz = p.z * scale;
    f32 sw = p.w * scale;
    f32 dx = sx - camera.x;
    f32 dy = sy - camera.y;
    f32 dz = sz - camera.z;
    f32 x = view->row0.x * dx + view->row1.x * dy + view->row2.x * dz;
    f32 y = view->row0.y * dx + view->row1.y * dy + view->row2.y * dz;
    f32 z = view->row0.z * dx + view->row1.z * dy + view->row2.z * dz;
    f32 farther = (0.0f + sw) + z;
    f32 nearer = (0.0f - sw) + z;
    f32 reach = radius * scale - nearer;
    f32 grown_x = view->side.x * sw;
    f32 grown_y = view->side.y * sw;
    f32 limit_x = view->slope.x * z;
    f32 limit_y = view->slope.y * z;
    f32 ax = __builtin_fabsf(x);
    f32 ay = __builtin_fabsf(y);
    s32 result = 1;
    u32 steps;

    if (below(reach) || !below(0.0f - farther) || below(limit_x - (ax - grown_x)) ||
        below(limit_y - (ay - grown_y))) {
        *fade = 0;
        return -1;
    }

    if (!below(farther - view->planes.x) || below(nearer - view->planes.y) ||
        below(limit_x * view->outer.x - (ax + grown_x * view->side.z)) ||
        below(limit_y * view->outer.y - (ay + grown_y * view->side.z))) {
        result = 0;
    }

    steps = (u32)(s32)reach >> 7;
    *fade = steps > 0x80 ? 0x80 : (s32)steps;
    return result;
}
