/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' 3x3 transpose (ASM_FUNC in src/levels/shared/L01_0040EE50.c, one copy in each
 * level), in C: written from what the hand-written routine's instructions do (three lq, the MMI
 * word interleaves pextlw, pextuw, pcpyld and pcpyud, three sq); handdiff.py checks it against
 * hostgen's translation of the retail routine. Each new row is a column of the source's 3x3 part
 * with 0 as its fourth word; every row is loaded before the first store, and the low four bits of
 * each address are ignored (whole quadwords). */
#include "common.h"

void func_L01_0040EE50(void *dst, void *src) {
    u32 *s = (u32 *)((u32)src & ~15);
    u32 *d = (u32 *)((u32)dst & ~15);
    u32 a[4];
    u32 b[4];
    u32 c[4];
    int i;

    for (i = 0; i < 4; i++) {
        a[i] = s[i];
        b[i] = s[4 + i];
        c[i] = s[8 + i];
    }
    for (i = 0; i < 3; i++) {
        d[i * 4 + 0] = a[i];
        d[i * 4 + 1] = b[i];
        d[i * 4 + 2] = c[i];
        d[i * 4 + 3] = 0;
    }
}
