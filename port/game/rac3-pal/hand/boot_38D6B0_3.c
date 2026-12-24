/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's rotation of a vector by a quaternion, the boot program's copy, in C:
 * hand-written VU0 assembly in the decompilation. */
#include "common.h"

/* Rotates the vector v by the quaternion q, scaled by the square root of two: writes
 * v + a x (a x v + w v) to dst, with a = q * sqrt(2) and w its last lane. v's w is kept. */
void func_0038DC30(void *dst, void *v, void *q) {
    f32 *pv = (f32 *)((u32)v & ~15u);
    f32 *pq = (f32 *)((u32)q & ~15u);
    f32 *pd = (f32 *)((u32)dst & ~15u);
    f32 a[4], p[4], t[3], acc[3];
    f32 root2 = 1.41421353816986083984f;
    s32 i;

    for (i = 0; i < 4; i++) {
        a[i] = pq[i];
    }
    for (i = 0; i < 4; i++) {
        p[i] = pv[i];
    }
    for (i = 0; i < 4; i++) {
        a[i] = a[i] * root2;
    }

    /* t = a x p + p * a.w */
    acc[0] = a[1] * p[2];
    acc[1] = a[2] * p[0];
    acc[2] = a[0] * p[1];
    for (i = 0; i < 3; i++) {
        acc[i] = acc[i] + p[i] * a[3];
    }
    t[0] = acc[0] - p[1] * a[2];
    t[1] = acc[1] - p[2] * a[0];
    t[2] = acc[2] - p[0] * a[1];

    /* p = p + a x t */
    acc[0] = a[1] * t[2];
    acc[1] = a[2] * t[0];
    acc[2] = a[0] * t[1];
    for (i = 0; i < 3; i++) {
        acc[i] = acc[i] + p[i] * 1.0f;
    }
    p[0] = acc[0] - t[1] * a[2];
    p[1] = acc[1] - t[2] * a[0];
    p[2] = acc[2] - t[0] * a[1];

    for (i = 0; i < 4; i++) {
        pd[i] = p[i];
    }
}
