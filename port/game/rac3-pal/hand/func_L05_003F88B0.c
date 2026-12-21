/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* ASM_FUNC in src/levels/shared/L05_003F88B0.c, in C: written from what the hand-written routine's
 * instructions do; handdiff.py checks it against hostgen's translation of the retail routine. The
 * record at 0x001EA6C0: with a pointer at +0x18 and a negative count at +0x1C, minus the sum of the
 * pointed-to word at +0x98 and the count, shifted right by 5 as an unsigned word; -1 otherwise. */
#include "common.h"

extern s32 D_L05_001EA6C0[];

s32 func_L05_003F88B0(void) {
    s32 *rec = D_L05_001EA6C0;
    s32 p = rec[6];
    s32 n = rec[7];

    if (p == 0) {
        return -1;
    }
    if (n >= 0) {
        return -1;
    }
    return (u32)(-(*(s32 *)(p + 0x98) + n)) >> 5;
}
