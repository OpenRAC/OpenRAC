/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere lookup of frontbin (the front end's program), in C: hand-written VU0
 * macro-mode assembly in the decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). Written from what
 * the routine's instructions do, operation for operation; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

extern s32 D_001DA6A8; /* the index of the last sphere */

/* One if `v` is outside -1..1, as the translation's vclipw judges it: an exponent of 255 with a
 * nonzero mantissa is not outside (the console's own unit reads it as a large number). */
static int clipped(f32 v) {
    union {
        f32 f;
        u32 u;
    } bits;
    u32 size;

    bits.f = v;
    size = bits.u & 0x7FFFFFFF;
    return size > 0x3F800000 && size <= 0x7F800000;
}

/* The bits of a float's sign. */
static u32 sign_bit(f32 v) {
    union {
        f32 f;
        u32 u;
    } bits;

    bits.f = v;
    return bits.u >> 31;
}

/* Finds the first sphere (centre, radius squared in w) that holds `at`, and tests `at` with that
 * sphere's matrix. When it is inside the matrix's box it gives the sphere's number and the depth
 * (0 to 1) and returns 1. */
s32 func_003CCE20(f32 *at, f32 *depth, s32 *number) {
    f32 *spheres = (f32 *)0x2FE000;
    f32 *matrices = (f32 *)0x2FE200;
    f32 *end = spheres + D_001DA6A8 * 4;
    f32 *sphere = spheres;
    f32 *p = (f32 *)((u32)at & ~15);
    f32 x = p[0];
    f32 y = p[1];
    f32 z = p[2];
    f32 w = 1.0f + 0.0f;
    s32 index = -1;
    f32 *m;
    f32 out[4];
    int i;

    for (;;) {
        f32 dx = x - sphere[0];
        f32 dy = y - sphere[1];
        f32 dz = z - sphere[2];
        f32 radius = 0.0f + sphere[3];
        f32 distance;

        dx = dx * dx;
        dy = dy * dy;
        dz = dz * dz;
        distance = dx + dy;
        distance = distance + dz;
        index++;
        if (sign_bit(distance - radius) != 0) {
            break;
        }
        if (sphere == end) {
            return 0;
        }
        sphere += 4;
    }

    m = matrices + index * 32;
    for (i = 0; i < 4; i++) {
        f32 sum = m[i] * x;

        sum = sum + m[4 + i] * y;
        sum = sum + m[8 + i] * z;
        out[i] = sum + m[12 + i] * w;
    }
    if (clipped(out[0]) || clipped(out[1]) || clipped(out[2])) {
        return 0;
    }
    out[0] = out[0] + 1.0f;
    out[0] = 0.5f * out[0];
    *number = index;
    *depth = out[0];
    return 1;
}
