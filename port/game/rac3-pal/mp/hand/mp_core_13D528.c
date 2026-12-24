/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Two vector routines of the multiplayer program, which the levels' C calls, in C: the ground's and
 * the walls' normals, and the random points in a shape. The decompilation has routines that start a
 * few instructions before each and store to the destination first (mp_core_13D508.c), and nothing at
 * these addresses. The callers often give one vector for both, so that store would lose it. In
 * hostgen.json "ps2_float", operation for operation. */
#include "common.h"
#include "vu0.h"

/* Writes src's direction to dst, with 0 in w: the quotient 1 / length is taken first. */
void func_0013D528(void* dst, void* src) {
    const vu0_v4 from = *(vu0_v4*)((u32)src & ~15u);
    vu0_v4* to = (vu0_v4*)((u32)dst & ~15u);
    const f32 plane = from.x * from.x + from.y * from.y;
    const f32 over_length = 1.0f / __builtin_sqrtf(plane + from.z * from.z);

    to->x = from.x * over_length;
    to->y = from.y * over_length;
    to->z = from.z * over_length;
    to->w = 0.0f;
}

/* Writes src times scale to dst, all four floats. */
void func_0013D590(void* dst, void* src, f32 scale) {
    const f32* from = (f32*)((u32)src & ~15u);
    f32* to = (f32*)((u32)dst & ~15u);
    s32 k;

    for (k = 0; k < 4; k++) {
        to[k] = from[k] * scale;
    }
}
