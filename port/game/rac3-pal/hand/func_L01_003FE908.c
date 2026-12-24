/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* ASM_FUNC in src/levels/shared/text/text_screen_enter.c (one copy in each level), in C: written from what the
 * hand-written routine's instructions do; handdiff.py checks it against hostgen's translation of the
 * retail routine. The word at 0x001EAA1C: -1 when it is negative, else its bits 5 and 6. */
#include "common.h"

extern u8 D_L01_001EAA00[];

s32 func_L01_003FE908(void) {
    s32 v = *(s32 *)(D_L01_001EAA00 + 0x1C);

    if (v < 0) {
        return -1;
    }
    return (v & 0x60) >> 5;
}
