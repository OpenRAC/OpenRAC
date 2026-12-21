/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A memcmp of doublewords (ASM_FUNC in src/levels/shared/L03_003FB6C8.c), in C: written from what
 * the hand-written routine's instructions do; handdiff.py checks it against hostgen's translation
 * of the retail routine. It compares at least one doubleword (ld, which ignores the low three bits
 * of the address), n counting bytes down by 8 a word, and returns 1 when every word compared is the
 * same, 0 at the first that is not. */
#include "common.h"

s32 func_L03_003FB6C8(void *a, void *b, s32 n) {
    u32 p = (u32)a;
    u32 q = (u32)b;

    do {
        u64 x = *(u64 *)(p & ~7);
        u64 y;
        p += 8;
        y = *(u64 *)(q & ~7);
        q += 8;
        n -= 8;
        if (x != y) {
            return 0;
        }
    } while (n > 0);
    return 1;
}
