/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routine of the boot program's unit src/boot_elf/text/3D4068.c,
 * in C, written from what the instructions do; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

extern u8 D_00227640[];

/* The low five bits of the word at D_00227640 + 0x1C; -1 when the word is negative or they are all
 * set. */
s32 func_003D59E8(void) {
    s32 state = *(s32 *)(D_00227640 + 0x1C);
    s32 low = state & 0x1F;

    if (state < 0 || low == 0x1F) {
        return -1;
    }

    return low;
}
