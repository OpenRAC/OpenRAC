/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's copy through the scratchpad, in C: hand-written assembly in the decompilation
 * (ASM_FUNC in src/levels/shared/L01_00436940.c). The console moves each block with the two
 * scratchpad DMA channels (toSPR, then fromSPR); the C makes the same copies itself, so the data
 * also stays in the scratchpad as it does there. handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

#define SPR_BASE 0x70000000u

/* The address a DMA channel reaches for `madr`: RAM, or one of the port's own regions. */
static u32 dma_address(u32 madr) {
    if ((madr >> 28) == 0xE || (madr >> 28) == 0x5) {
        return madr & ~15u;
    }
    return madr & 0x01FFFFF0u;
}

/* Copies one quadword as two doublewords. */
static void copy_quad(u32 to, u32 from) {
    *(u64*)to = *(u64*)from;
    *(u64*)(to + 8) = *(u64*)(from + 8);
}

/* Copies `count` quadwords from `src` to `dst`, at most 1024 (the scratchpad's size) at a time.
 * As in retail, a block is at least one pass: a negative count moves its low 16 bits. */
void func_L01_004369B8(u8* dst, u8* src, s32 count) {
    u32 to = (u32)dst;
    u32 from = (u32)src;

    do {
        s32 block = count < 0x400 ? count : 0x400;
        u32 quads = block & 0xFFFF;
        u32 k;

        for (k = 0; k < quads; k++) {
            copy_quad(SPR_BASE + ((16 * k) & 0x3FF0), dma_address(from + 16 * k));
        }
        for (k = 0; k < quads; k++) {
            copy_quad(dma_address(to + 16 * k), SPR_BASE + ((16 * k) & 0x3FF0));
        }

        from += block << 4;
        to += block << 4;
        count -= block;
    } while (count > 0);
}
