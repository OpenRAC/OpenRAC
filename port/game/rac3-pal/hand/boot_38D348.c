/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's VU0 vector helpers of the boot program, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/text/38D348.c). func_0038D438 packs a colour kept as four floats into one
 * word; func_0038D348 scales a vector to a given length. Each was written from what the routine's
 * instructions do, operation for operation, for hostgen.json "ps2_float". The VU0
 * registers they leave are read by no caller. */
#include "common.h"
#include "vu0.h"

/* The four floats of src, each truncated to an integer, their low bytes packed x first. */
s32 func_0038D438(void* src) {
    vu0_v4 v = *(vu0_v4*)((u32)src & ~15u);
    u32 x = (u32)(s32)v.x & 0xFF;
    u32 y = (u32)(s32)v.y & 0xFF;
    u32 z = (u32)(s32)v.z & 0xFF;
    u32 w = (u32)(s32)v.w & 0xFF;

    return (s32)(x | (y << 8) | (z << 16) | (w << 24));
}

/* Writes src's x, y and z scaled to the length len to dst (zeros for a vector whose squared length
 * is zero), with src's w. The assembly leaves v0 alone; the 0 is the translation's. */
void func_0038D348(void* dst, void* src, f32 len) {
    vu0_v4 v = *(vu0_v4*)((u32)src & ~15u);
    union {
        f32 f;
        u32 u;
    } sum;
    f32 one = 0.0f + 1.0f;
    f32 xx = v.x * v.x;
    f32 yy = v.y * v.y;
    f32 zz = v.z * v.z;
    f32 xy = xx + yy;

    sum.f = xy + one * zz;

    if (sum.u != 0) {
        f32 q = len / __builtin_sqrtf(sum.f); /* rsqrt: the root cut, then the quotient */

        v.x = v.x * q;
        v.y = v.y * q;
        v.z = v.z * q;
    } else {
        v.x = 0.0f + 0.0f;
        v.y = 0.0f + 0.0f;
        v.z = 0.0f + 0.0f;
    }

    *(vu0_v4*)((u32)dst & ~15u) = v;

}
