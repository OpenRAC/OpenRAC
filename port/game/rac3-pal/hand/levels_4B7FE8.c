/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' colour setter, in C: hand-written assembly in the decompilation (ASM_FUNC in
 * src/levels/shared/L01_004B7FC0.c, one copy in each level). Written from what the routine's
 * instructions do, in the same order; handdiff.py checks it against hostgen's translation of the
 * retail routine. */
#include "common.h"

extern u8 *D_L01_001E0EE4;   /* the base of the colour arrays */
extern u8 *D_L01_0023C500[]; /* a class of objects for each value of byte 29 */

/* Puts the colour's high bits into the low six bits of the object's first three words, and writes
 * the packed colour into each place that the object's class lists for it. */
void func_L01_004B7FE8(u8 *obj, u32 red, u32 green, u32 blue) {
    u32 r = red >> 2;
    u32 g = green >> 2;
    u32 b = blue >> 2;
    u32 *words = (u32 *)obj;
    u32 w0 = words[0];
    u32 w1 = words[1];
    u32 w2 = words[2];
    u8 flags = obj[30];
    u16 slot = *(u16 *)(obj + 20);
    u8 *base;
    u8 *cls;
    u8 *list;
    u32 offset;
    u32 colour;
    u32 first;

    obj[30] = flags | 2;
    words[0] = (w0 & ~63) | r;
    words[1] = (w1 & ~63) | g;
    words[2] = (w2 & ~63) | b;

    if (slot == 0xFFFF) {
        return;
    }

    base = D_L01_001E0EE4 + (slot << 4);
    cls = D_L01_0023C500[obj[29]];
    colour = (r << 2) | (g << 10) | (b << 18) | 0x80000000;
    first = *(u16 *)(cls + obj[31] * 2 + 120);
    list = first + *(u8 **)(cls + 52);

    /* A zero entry means there is no list. */
    if (first != 0) {
        s32 count = *(u16 *)list;

        list += 2;
        offset = *(u16 *)list;
        list += 2;
        do {
            u32 *at = (u32 *)(offset + base);

            count--;
            *at = colour;
            offset = *(u16 *)list;
            list += 2;
        } while (count > 0);
    }
}
