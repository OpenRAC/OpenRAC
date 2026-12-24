/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* moby_set_colour (ASM_FUNC in src/levels/shared/moby/moby_set_colour.c, one copy in each level), in C:
 * written from what the hand-written routine's instructions do; handdiff.py checks it against
 * hostgen's translation of the retail routine. The doubleword at +0x38 keeps its low word and takes
 * the three colour components in its upper bytes (dsll32 by 0, 8 and 16: each argument's low bits
 * from bit 32, 40 and 48 up, or-ed together, so a component over 0xFF spills into the next). */
#include "common.h"

void func_L01_0043B9E8(void *moby, s32 r, s32 g, s32 b) {
    u64 *at = (u64 *)((u32)moby + 0x38);
    u64 v = *at;

    v = (u32)v;
    v |= (u64)(u32)r << 32;
    v |= (u64)(u32)g << 40;
    v |= (u64)(u32)b << 48;
    *at = v;
}
