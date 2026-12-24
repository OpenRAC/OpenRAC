/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's scaling of a vector in the plane, the boot program's: hand-written VU0 assembly, in C.
 * In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* Writes src's x and y scaled to the length len to dst (zeros for a vector whose squared length in
 * the plane is zero), with src's z and w. */
void func_0038D398(void *dst, void *src, f32 len) {
    vu0_v4 v = *(vu0_v4 *)((u32)src & ~15u);
    union {
        f32 f;
        u32 u;
    } sum;
    f32 xx = v.x * v.x;
    f32 yy = v.y * v.y;

    sum.f = xx + yy;

    if (sum.u != 0) {
        f32 q = len / __builtin_sqrtf(sum.f); /* rsqrt: the root cut, then the quotient */

        v.x = v.x * q;
        v.y = v.y * q;
    } else {
        v.x = 0.0f + 0.0f;
        v.y = 0.0f + 0.0f;
    }

    *(vu0_v4 *)((u32)dst & ~15u) = v;
}
