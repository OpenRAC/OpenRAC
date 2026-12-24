/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's unpacking of a packed joint transform, the boot program's copy, in C: hand-written VU0
 * assembly in the decompilation (ASM_FUNC in src/boot_elf/text/38D6B0.c). Written from what the routine's
 * instructions do. */
#include "common.h"
#include "vu0.h"

/* A float vector or the same words as integers. */
typedef union {
    vu0_v4 f;
    s32 i[4];
} __attribute__((aligned(16))) Quad;

/* Unpacks twelve halfwords into three vectors: the first signed with 15 fraction bits; the second's
 * x, y and z unsigned with 12; the third's x, y and z whole numbers. The last two keep their fourth
 * halfword as an integer. v0 is left holding the second vector's x as bits (halfword 4 times 8). */
s32 func_0038DDF0(void* src, void* dst) {
    s16* in = (s16*)src;
    u16* uin = (u16*)src;
    Quad first;
    Quad second;
    Quad third;
    u32 left;

    left = uin[4] << 3;

    first.f.x = (f32)in[0] / 32768.0f;
    first.f.y = (f32)in[1] / 32768.0f;
    first.f.z = (f32)in[2] / 32768.0f;
    first.f.w = (f32)in[3] / 32768.0f;

    second.f.x = (f32)(uin[4] << 3) / 32768.0f;
    second.f.y = (f32)(uin[5] << 3) / 32768.0f;
    second.f.z = (f32)(uin[6] << 3) / 32768.0f;
    second.i[3] = uin[7] << 3;

    third.f.x = (f32)in[8];
    third.f.y = (f32)in[9];
    third.f.z = (f32)in[10];
    third.i[3] = in[11];

    *(Quad*)((u32)dst & ~15u) = first;
    *(Quad*)(((u32)dst + 16) & ~15u) = second;
    *(Quad*)(((u32)dst + 32) & ~15u) = third;

    return left;
}
