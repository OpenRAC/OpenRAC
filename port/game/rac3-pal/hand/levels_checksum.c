/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's byte checksum of level 39, in C: hand-written assembly in the decompilation
 * (ASM_FUNC in src/levels/shared/L39_00590A38.c). Written from what the routine's instructions do;
 * handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"

/* Returns the sum of the bytes at `p`, taken two at a time; at least one pair is read. */
s32 func_L39_00590A38(u8* p, s32 size) {
    u32 sum = 0;

    do {
        sum += p[0];
        sum += p[1];
        p += 2;
        size -= 2;
    } while (size > 0);

    return sum;
}
