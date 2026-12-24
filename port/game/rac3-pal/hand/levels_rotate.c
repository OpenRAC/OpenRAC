/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's quaternion rotation of level 19, in C: hand-written VU0 assembly in the
 * decompilation (ASM_FUNC in src/levels/19_thran_asteroid_belt/L19_004044B0.c). Written from what
 * the routine's instructions do; handdiff.py checks it against hostgen's translation of the retail
 * routine. */
#include "common.h"
#include "vu0.h"

#define SQRT2 1.41421353816986083984375f /* 0x3FB504F3 */

/* Rotates the vector `v` by the quaternion `quat` into `out`, which keeps v's w. */
void func_L19_004044B0(void* out, void* v, void* quat) {
    vu0_v4 q = *(vu0_v4*)((u32)quat & ~15u);
    vu0_v4 p = *(vu0_v4*)((u32)v & ~15u);
    vu0_v4 t, r;

    q.x = q.x * SQRT2;
    q.y = q.y * SQRT2;
    q.z = q.z * SQRT2;
    q.w = q.w * SQRT2;

    /* t = q x p - q.w * p */
    t.x = q.y * p.z - p.x * q.w - p.y * q.z;
    t.y = q.z * p.x - p.y * q.w - p.z * q.x;
    t.z = q.x * p.y - p.z * q.w - p.x * q.y;

    /* r = p + q x t */
    r.x = q.y * t.z + p.x * 1.0f - t.y * q.z;
    r.y = q.z * t.x + p.y * 1.0f - t.z * q.x;
    r.z = q.x * t.y + p.z * 1.0f - t.x * q.y;
    r.w = p.w;

    *(vu0_v4*)((u32)out & ~15u) = r;
}
