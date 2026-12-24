/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' joint packing routine, in C: hand-written VU0 and multimedia assembly in the
 * decompilation (ASM_FUNC in src/levels/shared/L01_00440AD8.c, one copy in each level). Written
 * from what the routine's instructions do, in the same order; handdiff.py checks it against
 * hostgen's translation of the retail routine. */
#include "common.h"

static f32 *quad(u8 *p) {
    return (f32 *)((u32)p & ~15);
}

static s32 clamp(s32 v, s32 low, s32 high) {
    v = v > low ? v : low;
    return v < high ? v : high;
}

/* Packs `count` matrices of 64 bytes into records of 32 bytes: the first row as signed 1.15
 * fixed point (held to 16 bits), the second as 1.15 halved three times over (held to 0..0xFFFF)
 * and the third as integers, the last two without their w. */
void func_L01_00441740(u8 *out, u8 *in, s32 count) {
    f32 first[4];
    f32 second[4];
    f32 third[4];
    int i;

    for (i = 0; i < 4; i++) {
        first[i] = quad(in)[i];
    }
    for (i = 0; i < 4; i++) {
        second[i] = quad(in + 16)[i];
    }
    for (i = 0; i < 4; i++) {
        third[i] = quad(in + 32)[i];
    }
    do {
        u16 a[4];
        u16 b[4];
        u16 c[4];

        for (i = 0; i < 4; i++) {
            u32 v;

            a[i] = clamp((s32)(first[i] * 32768.0f), -32768, 32767);
            v = (u32)(s32)(second[i] * 32768.0f);
            b[i] = clamp((s32)(v >> 3), 0, 0xFFFF);
            c[i] = (s32)third[i];
        }
        b[3] = 0;
        c[3] = 0;

        /* The next matrix is read before this one's record is written. */
        for (i = 0; i < 4; i++) {
            first[i] = quad(in + 64)[i];
        }
        for (i = 0; i < 4; i++) {
            second[i] = quad(in + 80)[i];
        }
        for (i = 0; i < 4; i++) {
            third[i] = quad(in + 96)[i];
        }

        *(u64 *)((u32)out & ~7) = *(u64 *)a;
        *(u64 *)((u32)(out + 8) & ~7) = *(u64 *)b;
        count--;
        *(u64 *)((u32)(out + 16) & ~7) = *(u64 *)c;
        in += 64;
        out += 32;
    } while (count > 0);
}
