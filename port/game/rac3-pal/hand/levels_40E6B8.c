/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Vector routines of the levels' shared code, in C: hand-written VU0 assembly in the
 * decompilation. They limit a vector's length (in 3D or in the plane) and reflect one vector
 * about another. Vectors are quadwords: the address's low four bits are dropped. */
#include "common.h"

typedef union {
    f32 f;
    s32 i;
} FloatBits;

static void load4(f32 *v, void *p) {
    f32 *q = (f32 *)((u32)p & ~15u);
    s32 i;

    for (i = 0; i < 4; i++) {
        v[i] = q[i];
    }
}

static void store4(void *p, f32 *v) {
    f32 *q = (f32 *)((u32)p & ~15u);
    s32 i;

    for (i = 0; i < 4; i++) {
        q[i] = v[i];
    }
}

static s32 bits(f32 x) {
    FloatBits u;

    u.f = x;
    return u.i;
}

/* Shortens src to length max (x, y, z) when it is at least that long; returns 1 and writes dst
 * then, else 0. */
s32 func_L01_0040E6B8(void *dst, void *src, f32 max) {
    f32 v[4];
    f32 xx, yy, zz, sum, length, room;

    load4(v, src);
    xx = v[0] * v[0];
    yy = v[1] * v[1];
    zz = v[2] * v[2];
    sum = xx + yy;
    sum = sum + 1.0f * zz;
    length = __builtin_sqrtf(sum);
    sum = 0.0f + length;
    room = max - length;

    /* The test reads the bits of the length and of y squared together. */
    if ((bits(sum) == 0 && bits(yy) == 0) || bits(room) > 0) {
        return 0;
    }

    length = max / sum;
    v[0] = v[0] * length;
    v[1] = v[1] * length;
    v[2] = v[2] * length;
    store4(dst, v);
    return 1;
}

/* The same in the x-y plane; z and w are copied. */
s32 func_L01_0040E728(void *dst, void *src, f32 max) {
    f32 v[4];
    f32 xx, yy, sum, length, room;

    load4(v, src);
    xx = v[0] * v[0];
    yy = v[1] * v[1];
    sum = xx + yy;
    length = __builtin_sqrtf(sum);
    sum = 0.0f + length;
    room = max - length;

    if ((bits(sum) == 0 && bits(yy) == 0) || bits(room) > 0) {
        return 0;
    }

    length = max / sum;
    v[0] = v[0] * length;
    v[1] = v[1] * length;
    store4(dst, v);
    return 1;
}

/* Reflects the reversed src about normal (made unit length): a src going into the surface comes
 * back out. A src already leaving it (negative dot product of -src and the normal) is copied. */
void func_L01_0040E790(void *dst, void *src, void *normal) {
    f32 v[4], n[4], sq[4], r[3];
    f32 length2, inverse, dot;
    s32 i;

    load4(v, src);
    load4(n, normal);
    for (i = 0; i < 3; i++) {
        v[i] = 0.0f - v[i];
    }
    for (i = 0; i < 3; i++) {
        sq[i] = n[i] * n[i];
    }
    length2 = sq[0] + sq[1];
    length2 = length2 + 1.0f * sq[2];
    /* rsqrt.s: the root is cut first, then divided. */
    inverse = 1.0f / __builtin_sqrtf(length2);
    for (i = 0; i < 3; i++) {
        n[i] = n[i] * inverse;
    }
    for (i = 0; i < 3; i++) {
        sq[i] = v[i] * n[i];
    }
    dot = sq[0] + sq[1];
    dot = dot + 1.0f * sq[2];
    for (i = 0; i < 3; i++) {
        n[i] = n[i] * dot;
    }

    if (bits(dot) < 0) {
        load4(v, src);
        store4(dst, v);
        return;
    }

    for (i = 0; i < 3; i++) {
        r[i] = n[i] - v[i];
    }
    for (i = 0; i < 3; i++) {
        r[i] = r[i] + r[i];
    }
    for (i = 0; i < 3; i++) {
        v[i] = v[i] + r[i];
    }
    store4(dst, v);
}
