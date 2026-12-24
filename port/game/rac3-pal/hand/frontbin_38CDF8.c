/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's vector interpolation of frontbin (the front end's program), in C: hand-written
 * VU0 macro-mode assembly. Written from what the routine's instructions do, operation for
 * operation; handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"

/* Sets dst to a - a * t + b * t in x, y and z, with a's w. The vectors are whole quadwords. */
void func_0038CDF8(void *dst, void *a, void *b, f32 t) {
    f32 *d = (f32 *)((u32)dst & ~15);
    f32 *p = (f32 *)((u32)a & ~15);
    f32 *q = (f32 *)((u32)b & ~15);
    f32 from[4];
    f32 to[4];
    int i;

    for (i = 0; i < 4; i++) {
        from[i] = p[i];
        to[i] = q[i];
    }
    for (i = 0; i < 3; i++) {
        f32 sum = from[i] + 0.0f;

        sum = sum - from[i] * t;
        from[i] = sum + to[i] * t;
    }
    for (i = 0; i < 4; i++) {
        d[i] = from[i];
    }
}
