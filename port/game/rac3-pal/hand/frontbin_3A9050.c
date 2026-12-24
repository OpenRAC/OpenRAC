/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's two VIF1 DMA interrupt handlers of the front end, in C: hand-written
 * assembly in the decompilation. The first clears the busy bits in D_001D8014 and restarts the
 * transfer. */
#include "common.h"

/* The VIF1 channel's control and tag address registers. */
#define VIF1_CHCR (*(volatile u32 *)0x10009000)
#define VIF1_TADR (*(volatile u32 *)0x10009030)

extern u32 D_001D8014;

/* End-of-transfer handler of the first path (VIF1): when a tag is queued, the busy bit of the
 * finished transfer's kind is cleared and the channel is started again. */
s32 func_003A9B40(void) {
    u32 chcr = VIF1_CHCR;
    u32 tadr = VIF1_TADR;
    u32 tag = chcr & 0x03FF0000;

    /* Nothing queued, or the channel is not in chain mode. */
    if (tadr == 0 || (chcr & 0xC) == 0) {
        return 0;
    }
    /* An "end" tag: all the first path's transfers are done. */
    if ((chcr & 0x70000000) == 0x70000000) {
        D_001D8014 &= ~0x1F;
        return 0;
    }
    if (tag & 0x02000000) {
        switch (tag) {
        case 0x02010000:
            D_001D8014 &= ~0x2;
            break;
        case 0x02020000:
            D_001D8014 &= ~0x4;
            break;
        case 0x02040000:
            D_001D8014 &= ~0x8;
            break;
        case 0x02080000:
            D_001D8014 &= ~0x10;
            break;
        }
    }
    VIF1_CHCR = chcr | 0x100;
    return 0;
}

/* End-of-transfer handler of the second path: the disc's code only reads the channel registers
 * (its leading break is a debugger trap, not reproduced). */
s32 func_003A9C40(void) {
    (void)VIF1_CHCR;
    (void)VIF1_TADR;
    return 0;
}
