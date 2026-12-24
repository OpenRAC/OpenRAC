/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routine of the boot program's unit src/boot_elf/text/398190.c,
 * in C, written from what the instructions do and in their order; handdiff.py checks it against
 * hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

/* One entry's tag: the first quadword half is cleared, then the two offsets, the two sizes as
 * powers of two, and the mode. */
typedef struct {
    u64 clear;
    s16 x;
    s16 y;
    u8 width_log;
    u8 height_log;
    s16 mode;
} Tag;

extern s32 D_001D9C00; /* how many entries are done */
extern u8 D_00226000[];

/* Writes a 16-byte tag at D_00226000 for each entry of four words: x, y (in 64ths),
 * width and height. A negative width marks mode 20 (else 19), and the sizes are then made
 * positive. */
void func_00398998(s32 *entry, s32 count) {
    Tag *tag = (Tag *)D_00226000;

    D_001D9C00 = 0;

    if (count <= 0) {
        return;
    }

    for (;;) {
        s32 x = entry[0];
        s32 y = entry[1];
        s32 width = entry[2];
        s32 height = entry[3];
        s32 done;

        entry += 4;
        tag->y = x >> 6;
        tag->x = y >> 6;
        tag->mode = 19;

        if (width < 0) {
            tag->mode = 20;
            width = -(u32)width;

            if (height <= 0) {
                height = -(u32)height;
            }
        }

        done = D_001D9C00;
        tag->width_log = 30 - plzcw_asm(width);
        tag->height_log = 30 - plzcw_asm(height);
        tag->clear = 0;
        done++;
        D_001D9C00 = done;
        tag++;

        if (done >= count) {
            break;
        }
    }
}
