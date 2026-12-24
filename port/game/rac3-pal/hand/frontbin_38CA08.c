/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's scratchpad copy of frontbin (hand-written assembly in src/frontbin/38CA08.c),
 * in C. Retail starts the fromSPR DMA channel; the port has no such hardware, so the copy is made
 * here, as the channel makes it. handdiff.py checks it against hostgen's translation of the retail
 * routine. */
#include "common.h"

/* Copies qwc quadwords from the scratchpad at sadr to main memory at madr. Returns the value
 * written to the channel's control register. */
s32 func_0038CD80(u32 madr, u32 sadr, u32 qwc) {
    u32 count = qwc & 0xFFFF;
    u32 k;

    for (k = 0; k < count; k++) {
        u32 to = madr + 16 * k;
        u32 from = 0x70000000 + ((sadr + 16 * k) & 0x3FF0);

        /* The port's own regions are kept whole; anything else drops to the 32 MB of RAM. */
        if ((to >> 28) == 0xE || (to >> 28) == 0x5) {
            to &= ~15;
        } else {
            to &= 0x01FFFFF0;
        }

        ((u64 *)to)[0] = ((u64 *)from)[0];
        ((u64 *)to)[1] = ((u64 *)from)[1];
    }

    return 0x100;
}
