/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* libmpeg's adding of a macroblock's residual to its prediction (ASM_FUNC in
 * src/boot_elf/core/132B98.c), in C: written from what the hand-written routine's instructions do
 * and in their order; handdiff.py checks it against hostgen's translation of the retail routine.
 * The port plays movies with its own player (host/movie.c), so nothing runs it in play.
 *
 * 24 rows of 16 halfwords (the 16x16 luma block and the two 8x8 chroma blocks) from the residual at
 * `res` and the prediction at `pred` are added as halfwords (paddh, wrapping at 16 bits), clamped
 * as signed halfwords to the quadword of 0x00FF halfwords at 0x00132D30 (pminh; read from memory, as
 * the routine reads it) and to 0 (pmaxh), and packed to bytes (ppacb, the low byte of each) at
 * `dst`, four rows a pass: every quadword of a pass is loaded before its first store. The low four
 * bits of each address are ignored (lq, sq). */
#include "common.h"

void func_00132B98(s32 dst, s32 pred, s32 res) {
    u32 d = (u32)dst & ~15;
    u32 p = (u32)pred & ~15;
    u32 r = (u32)res & ~15;
    s32 rows = 24;
    s16 max[8];
    s16 a[64];
    s16 b[64];
    int i;

    for (i = 0; i < 8; i++) {
        max[i] = *(s16 *)(0x00132D30 + i * 2);
    }
    do {
        for (i = 0; i < 64; i++) {
            a[i] = *(s16 *)(r + i * 2);
        }
        for (i = 0; i < 64; i++) {
            b[i] = *(s16 *)(p + i * 2);
        }
        rows -= 4;
        for (i = 0; i < 64; i++) {
            s16 v = (s16)(a[i] + b[i]);
            if (v > max[i & 7]) {
                v = max[i & 7];
            }
            if (v < 0) {
                v = 0;
            }
            *(u8 *)(d + i) = (u8)v;
        }
        p += 0x80;
        d += 0x40;
        r += 0x80;
    } while (rows != 0);
}
