/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sprite record builder of the front end, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/frontbin/397D48.c), written from what its instructions do. */
#include "common.h"
#include "vu0.h"

/* One 16-byte record at 0x00226000. */
typedef struct {
    u64 clear;
    s16 y;
    s16 x;
    u8 logW;
    u8 logH;
    s16 kind;
} Record;

extern s32 D_001D9C00;

/* Makes `count` records from four words each (x and y in 1/64 units, width and height; a negative
 * width marks a flipped record). D_001D9C00 counts them. Returns v0 as the routine leaves it. */
s32 func_003985B8(s32* src, s32 count) {
    Record* out = (Record*)0x00226000;

    D_001D9C00 = 0;
    if (count <= 0) {
        return 0x00220000;
    }

    do {
        s32 x = src[0] >> 6;
        s32 y = src[1] >> 6;
        s32 width = src[2];
        s32 height = src[3];
        s32 next;

        src += 4;
        out->x = x;
        out->y = y;
        out->kind = 19;
        if (width < 0) {
            out->kind = 20;
            width = 0u - (u32)width;
            if (height <= 0) {
                height = 0u - (u32)height;
            }
        }

        out->logW = 30 - plzcw_asm(width);
        next = D_001D9C00 + 1;
        out->logH = 30 - plzcw_asm(height);
        out->clear = 0;
        D_001D9C00 = next;
        out++;
    } while (D_001D9C00 < count);

    return 0;
}
