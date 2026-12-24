/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The voice codec's level conversions and copies in the multiplayer program (hand-written assembly),
 * in C. */
#include "common.h"

/* Two to the power of x / scale, roughly: x moves the exponent of 1.0f, whose fraction then stands
 * in for the curve between two powers. */
static f32 power(f32 x, f32 scale) {
    union {
        s32 bits;
        f32 value;
    } result;

    result.bits = (s32)(1065353216.0f + x * scale); /* the bits of 1.0f */
    return result.value;
}

/* 2^x. */
f32 func_00184C60(f32 x) {
    return power(x, 8388608.0f);
}

/* e^x: the scale is 2^23 / ln 2. */
f32 func_00184C80(f32 x) {
    return power(x, 12102203.0f);
}

/* Clears bytes at dst, an even number. The callers pass a 0 between the two, which nothing reads. */
void* func_00184F30(void* dst, s32 unused, s32 bytes) {
    u16* to = dst;
    s32 i;

    for (i = 0; i < bytes / 2; i++) {
        to[i] = 0;
    }
    return dst;
}

/* Copies bytes from src to dst, an even number, also into VU0's memory. Retail copies the widest
 * units both addresses allow; after words or more, a last halfword on its own is written as 0. */
void* func_00184FF8(void* dst, const void* src, s32 bytes) {
    const u16* from = src;
    u16* to = dst;
    s32 count = bytes / 2;
    s32 i;

    for (i = 0; i < count; i++) {
        to[i] = from[i];
    }
    if (bytes > 15 && (((u32)dst | (u32)src) & 3) == 0 && (count & 1) != 0) {
        to[count - 1] = 0;
    }
    return dst;
}

/* Copies quadwords from VU0's memory (src, from 0x11004000 on) to dst: one more than bytes has. */
void func_00185108(void* dst, const void* src, s32 bytes) {
    const u32* from = src;
    u32* to = dst;
    s32 i;

    for (i = 0; i < (bytes / 16 + 1) * 4; i++) {
        to[i] = from[i];
    }
}
