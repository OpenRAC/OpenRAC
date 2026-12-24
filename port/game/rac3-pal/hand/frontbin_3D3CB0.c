/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routines of frontbin's unit src/frontbin/3D3CB0.c, in C, written
 * from what the instructions do; handdiff.py checks them against hostgen's translation of the
 * retail routines. */
#include "common.h"

/* The low five bits of the word at 0x22765C; -1 when the word is negative or they are all set. */
s32 func_003D5630(void) {
    s32 state = *(s32 *)0x0022765C;
    s32 low = state & 0x1F;

    if (state < 0 || low == 0x1F) {
        return -1;
    }

    return low;
}
