/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A routine of the levels' shared code, in C: hand-written VU0 assembly in the
 * decompilation. It scales a vector and packs it into four signed 16-bit numbers. */
#include "common.h"

/* Returns src * scale, each lane cut to an integer and clamped to 16 bits, x in the low half
 * word. */
unsigned long long func_L01_0040E8B0(void *src, f32 scale) {
    f32 *s = (f32 *)((u32)src & ~15u);
    f32 v[4];
    unsigned long long packed = 0;
    s32 i;

    for (i = 0; i < 4; i++) {
        v[i] = s[i] * scale;
    }
    for (i = 0; i < 4; i++) {
        s32 n = (s32)v[i];

        if (n > 0x7FFF) {
            n = 0x7FFF;
        }
        if (n < -0x8000) {
            n = -0x8000;
        }
        packed |= (unsigned long long)(n & 0xFFFF) << (16 * i);
    }
    return packed;
}
