/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Three vector routines of the boot program that nothing calls, in C: the decompilation has them as
 * inline VU0 assembly. Each first stores vector registers it never set, the caller's leftovers: they
 * are zeros here. In hostgen.json "ps2_float". */
#include "common.h"
#include "vu0.h"

/* Writes src's direction to dst, with 0 in w. */
void func_0012FE78(void *dst, void *src) {
    vu0_v4 *d = (vu0_v4 *)((u32)dst & ~15u);
    vu0_v4 zero = {0.0f, 0.0f, 0.0f, 0.0f};
    vu0_v4 v;
    f32 sum;
    f32 q;

    *d = zero;
    v = *(vu0_v4 *)((u32)src & ~15u);
    sum = v.x * v.x + v.y * v.y;
    sum = sum + v.z * v.z;
    q = 1.0f / __builtin_sqrtf(sum);
    v.x = v.x * q;
    v.y = v.y * q;
    v.z = v.z * q;
    v.w = 0.0f;
    *d = v;
}

/* Writes a - b to dst, all four floats. The routine saves two registers at dst + 0x30 first. */
void func_0012FED8(void *dst, void *a, void *b) {
    vu0_v4 *d = (vu0_v4 *)((u32)dst & ~15u);
    vu0_v4 zero = {0.0f, 0.0f, 0.0f, 0.0f};
    vu0_v4 v;
    vu0_v4 w;

    d[3] = zero;
    d[0] = zero;
    v = *(vu0_v4 *)((u32)a & ~15u);
    w = *(vu0_v4 *)((u32)b & ~15u);
    v.x = v.x - w.x;
    v.y = v.y - w.y;
    v.z = v.z - w.z;
    v.w = v.w - w.w;
    *d = v;
}

/* Writes src scaled by scale to dst, all four floats. */
void func_0012FF08(void *dst, void *src, f32 scale) {
    vu0_v4 *d = (vu0_v4 *)((u32)dst & ~15u);
    vu0_v4 zero = {0.0f, 0.0f, 0.0f, 0.0f};
    vu0_v4 v;

    *d = zero;
    v = *(vu0_v4 *)((u32)src & ~15u);
    v.x = v.x * scale;
    v.y = v.y * scale;
    v.z = v.z * scale;
    v.w = v.w * scale;
    *d = v;
}
