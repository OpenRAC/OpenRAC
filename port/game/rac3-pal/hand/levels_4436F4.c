/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' colour blend of an object, in C: hand-written assembly in the decompilation
 * (ASM_FUNC in src/levels/shared/L01_00440AD8.c, one copy in each level). Written from what the
 * routine's instructions do; handdiff.py checks it against hostgen's translation of the retail
 * routine. */
#include "common.h"

/* A record of the level's table, 128 bytes long. */
typedef struct {
    u8 pad00[0x40];
    u8 from[4];  /* 0x40 */
    u8 to[4];    /* 0x44 */
    u32 low;     /* 0x48 */
    u32 high;    /* 0x4C */
    u32 flags;   /* 0x50 */
    u8 pad54[0x2C];
} BlendRecord;

extern BlendRecord D_L01_001F0740[];
extern s32 func_L01_004435B8(void *at, f32 *amount, s32 *index);

/* Sets the object's colour word (0x3C) to the record's two colours mixed by the amount that
 * func_L01_004435B8 gives for it, and the word at 0x38 from the record and the amount. */
void func_L01_004436F4(u8 *obj) {
    struct {
        f32 amount;
        s32 index;
        u32 pad[6];
    } out;
    BlendRecord *record;
    s32 t;
    s32 rest;
    u32 colour;
    u32 low;
    u32 high;
    int i;

    if (func_L01_004435B8(obj + 0x10, &out.amount, &out.index) == 0) {
        return;
    }
    record = &D_L01_001F0740[out.index];
    if ((record->flags & 1) == 0) {
        return;
    }
    t = (s32)(255.0f * out.amount);
    rest = 255 - t;

    /* Each channel: the high bytes of the two 32-bit products, added without passing 255. */
    colour = 0;
    for (i = 0; i < 4; i++) {
        u32 a = (u32)((s16)rest * record->from[i]);
        u32 b = (u32)((s16)t * record->to[i]);
        u32 sum = ((a >> 8) & 0xFF) + ((b >> 8) & 0xFF);

        if (sum > 255) {
            sum = 255;
        }
        colour |= sum << (8 * i);
    }
    *(u32 *)(obj + 60) = colour;

    low = record->low;
    high = record->high;
    *(u32 *)(obj + 56) = low | (high << 8) | ((u32)t << 16);
}
