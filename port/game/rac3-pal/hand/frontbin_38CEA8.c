/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's vector lengths and distances of frontbin (the front end's program), in C: hand-written VU0
 * macro-mode assembly in the decompilation (ASM_FUNC in src/frontbin/38CEA8.c). The vectors are
 * read as whole quadwords (the low four bits of each address are ignored). Written from what the
 * routines' instructions do, operation for operation; handdiff.py checks each against hostgen's
 * translation of the retail routine. */
#include "common.h"

static f32 *quad(void *p) {
    return (f32 *)((u32)p & ~15);
}

/* The length of the vector's x and y. */
f32 func_0038CED8(void *v) {
    f32 *p = quad(v);
    f32 x = p[0] * p[0];
    f32 y = p[1] * p[1];

    return 0.0f + __builtin_sqrtf(x + y);
}

/* The length of the vector's x, y and z. */
f32 func_0038CEA8(void *v) {
    f32 *p = quad(v);
    f32 x = p[0] * p[0];
    f32 y = p[1] * p[1];
    f32 z = p[2] * p[2];
    f32 sum = x + y;

    return 0.0f + __builtin_sqrtf(sum + 1.0f * z);
}

/* The distance between two points in x and y. */
f32 func_0038CF38(void *a, void *b) {
    f32 *p = quad(a);
    f32 *q = quad(b);
    f32 x = p[0] - q[0];
    f32 y = p[1] - q[1];

    x = x * x;
    y = y * y;
    return 0.0f + __builtin_sqrtf(x + y);
}

/* The distance between two points in x, y and z. */
f32 func_0038CF00(void *a, void *b) {
    f32 *p = quad(a);
    f32 *q = quad(b);
    f32 x = p[0] - q[0];
    f32 y = p[1] - q[1];
    f32 z = p[2] - q[2];
    f32 sum;

    x = x * x;
    y = y * y;
    z = z * z;
    sum = x + y;
    return 0.0f + __builtin_sqrtf(sum + 1.0f * z);
}
