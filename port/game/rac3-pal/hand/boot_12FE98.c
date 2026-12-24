/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Three vector routines of the boot program's core, which the levels' matched C calls, in C: the
 * decompilation's C has routines that start a few instructions before each (boot_12FE78.c) and
 * nothing at these addresses. Written from what the instructions do, operation for operation, for
 * hostgen.json "ps2_float". The VU0 registers they leave are read by no caller. */
#include "common.h"
#include "vu0.h"

/* Writes src's direction to dst, with 0 in w: x, y and z over the root of their squares' sum, the
 * quotient 1 / root taken first. */
void func_0012FE98(void *dst, void *src) {
    vu0_v4 v = *(vu0_v4 *)((u32)src & ~15u);
    f32 xx = v.x * v.x;
    f32 yy = v.y * v.y;
    f32 zz = v.z * v.z;
    f32 xy = xx + yy;
    f32 root = 0.0f + __builtin_sqrtf(xy + zz);
    f32 q = 1.0f / root;

    v.x = v.x * q;
    v.y = v.y * q;
    v.z = v.z * q;
    v.w = 1.0f - 1.0f;
    *(vu0_v4 *)((u32)dst & ~15u) = v;
}

/* Writes a - b to dst, all four floats. */
void func_0012FEF0(void *dst, void *a, void *b) {
    vu0_v4 v = *(vu0_v4 *)((u32)a & ~15u);
    vu0_v4 w = *(vu0_v4 *)((u32)b & ~15u);

    v.x = v.x - w.x;
    v.y = v.y - w.y;
    v.z = v.z - w.z;
    v.w = v.w - w.w;
    *(vu0_v4 *)((u32)dst & ~15u) = v;
}

/* Writes src scaled by scale to dst, all four floats. */
void func_0012FF10(void *dst, void *src, f32 scale) {
    vu0_v4 v = *(vu0_v4 *)((u32)src & ~15u);

    v.x = v.x * scale;
    v.y = v.y * scale;
    v.z = v.z * scale;
    v.w = v.w * scale;
    *(vu0_v4 *)((u32)dst & ~15u) = v;
}
