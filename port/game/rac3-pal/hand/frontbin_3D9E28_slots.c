/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's slot release of frontbin (the front end's program), in C: hand-written assembly in the decompilation
 * (ASM_FUNC in src/frontbin/3D9E28.c). Each entry of a list has four 4-bit slots;
 * the routine takes one value out of them. Written from what the routine's instructions do;
 * handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"

/* An entry of the table D_001DA704 points to. */
typedef struct {
    u8 pad0[26];
    u16 slots; /* four 4-bit values, 0xF when free, filled from the low end */
    u8 pad1C[2];
    u8 flags; /* bit 0 is set when all four slots are free */
    u8 pad1F;
} SlotEntry;

extern u32 D_001DA704;

/* For each entry index in [list, end): removes `value` from its slots, moving the higher slots
 * down. */
void func_003DE9F8(u16* list, u16* end, s32 value) {
    u32 table = D_001DA704;
    u32 at = (u32)list;
    u32 v = value;

    while (at != (u32)end) {
        SlotEntry* entry = (SlotEntry*)((*(u16*)(at & ~1u) << 5) + table);
        u32 slots;

        at += 2;
        slots = *(u16*)((u32)&entry->slots & ~1u);
        if ((slots & 0xF) == v) {
            slots = (slots >> 4) | 0xF000;
        } else if ((slots & 0xF0) == v << 4) {
            slots = ((slots >> 4) & 0xFF0) | (slots & 0xF) | 0xF000;
        } else if ((slots & 0xF00) == v << 8) {
            slots = ((slots >> 4) & 0xF00) | (slots & 0xFF) | 0xF000;
        } else if ((slots & 0xF000) == v << 12) {
            slots |= 0xF000;
        } else {
            continue;
        }
        *(u16*)((u32)&entry->slots & ~1u) = slots;

        if (slots == 0xFFFF) {
            entry->flags |= 1;
        }
    }
}
