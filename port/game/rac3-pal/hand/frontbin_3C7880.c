/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's block allocator of frontbin (the front end's program), in C: hand-written assembly in the decompilation. A
 * bitmap at 0x2FB320 has a bit for each block. */
#include "common.h"

#define BLOCK_MAP 0x002FB320u

/* Gives back `count` blocks from `block` on (at least one is always taken). Freeing a block that is
 * already free stops the console with a trap. Returns 1. */
s32 func_003C7880(s32 block, s32 count) {
    do {
        u8 *byte = (u8 *)(BLOCK_MAP + ((u32)block >> 3));
        u32 old = *byte;
        u32 left = old & ~(1u << (block & 7));

        block++;
        count--;
        if (left == old) {
            for (;;) {
                /* the console's trap: nothing goes on from here */
            }
        }
        *byte = (u8)left;
    } while (count > 0);
    return 1;
}

/* Takes a run of `size` blocks and returns its first. Runs are only looked for at multiples of
 * `size` within each word of the bitmap, skipping full words; there is no end of the map. A run
 * that would cross the word's end is judged by the bits inside the word, and only those are set
 * (unless it starts exactly at bit 32, which goes on to the next word). */
s32 func_003C78E0(s32 size) {
    u32 *word = (u32 *)BLOCK_MAP;
    u32 ones = (1u << (size & 31)) - 1u;
    s32 first = -32;

    for (;;) {
        u32 used = *word++;
        u64 run;
        s32 bit;

        first += 32;
        if (used == 0xFFFFFFFFu) {
            continue;
        }
        run = ones;
        bit = 0;
        while (((u64)used & run) != 0) {
            run <<= size & 63;
            bit += size;
        }
        if (bit == 32) {
            continue;
        }
        word[-1] = used | (u32)run;
        return first + bit;
    }
}
