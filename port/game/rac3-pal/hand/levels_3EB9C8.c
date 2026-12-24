/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A routine of the levels' shared code, in C: hand-written VU0 assembly in the decompilation.
 * It takes the weighted sum of a vector's lanes, bilinear in two fractions.
 *
 * The arithmetic is written operation for operation (each VU0 result flushed). handdiff.py agreed
 * with hostgen's translation of these routines, which uses the host's arithmetic, so it was run
 * with them outside "ps2_float". */
#include "common.h"

/* What a VU0 multiply-add leaves: a zero of the value's sign when its exponent is zero. */
static f32 flush(f32 x) {
    union {
        f32 f;
        u32 u;
    } v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
        return v.f;
    }
    return x;
}

/* Returns values interpolated at (x, y): v->x and v->y are the pair at y = 0, z and w at y = 1,
 * with x and z at x = 0. */
f32 func_L01_003EFAA0(void *values, f32 x, f32 y) {
    f32 *v = (f32 *)((u32)values & ~15u);
    f32 one = flush(0.0f + 1.0f);
    f32 wx[4], wy[4], w[4];
    f32 sum;
    s32 i;

    wx[0] = flush(one - x);
    wx[1] = x;
    wx[2] = flush(one - x);
    wx[3] = x;
    wy[0] = flush(one - y);
    wy[1] = flush(one - y);
    wy[2] = y;
    wy[3] = y;

    for (i = 0; i < 4; i++) {
        w[i] = flush(wx[i] * wy[i]);
    }
    for (i = 0; i < 4; i++) {
        w[i] = flush(w[i] * v[i]);
    }

    sum = flush(w[0] + w[1]);
    sum = flush(sum + one * w[2]);
    return flush(sum + one * w[3]);
}
