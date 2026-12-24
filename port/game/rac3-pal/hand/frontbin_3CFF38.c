/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture upload list of frontbin, in C: hand-written VU0 assembly in the
 * decompilation. The twin of the boot program's func_003D02F0. */
#include "common.h"

typedef struct {
    u64 lo;
    u64 hi;
} Quad;

extern Quad D_001D75D0; /* the four quadwords every packet starts with */
extern Quad D_001D75E0;
extern Quad D_001D75F0;
extern Quad D_001D7600;
extern Quad D_001D7610; /* and its sixth */
extern u32 D_001DA050;  /* where the next packet goes */
extern s32 D_001DA668;  /* how many textures */
extern u32 D_002FD200[]; /* per texture: address, log2 of the side in the top four bits */
extern u8 D_002FD500[];  /* video memory blocks of each, copied from the scratchpad */

/* The DMA channel that copies from the scratchpad: control, memory address, quadword count,
 * scratchpad address. */
#define SPR_FROM_CHCR (*(volatile u32 *)0x1000D000)
#define SPR_FROM_MADR (*(volatile u32 *)0x1000D010)
#define SPR_FROM_QWC (*(volatile u32 *)0x1000D020)
#define SPR_FROM_SADR (*(volatile u32 *)0x1000D080)

/* sq: the whole quadword the address lies in. */
static void store_quad(u32 at, Quad q) {
    *(Quad *)(at & ~15) = q;
}

/* Appends the upload packets of every flagged texture, noting in the scratchpad the video memory
 * block each level went to. Flag bit 1 adds the full-size level before the half-size one. Stops
 * when video memory is full. Returns the next free block, times 256. */
s32 func_003CFF38(s32 address) {
    u32 block = (u32)address >> 8;
    u32 packet = D_001DA050;
    Quad head0 = *(Quad *)((u32)&D_001D75D0 & ~15);
    Quad head1 = *(Quad *)((u32)&D_001D75E0 & ~15);
    Quad head2 = *(Quad *)((u32)&D_001D75F0 & ~15);
    Quad head3 = *(Quad *)((u32)&D_001D7600 & ~15);
    Quad head5 = *(Quad *)((u32)&D_001D7610 & ~15);
    u32 flag = 0x70003C00;
    u32 end = D_001DA668 + 0x70003C00;
    u32 *texture = D_002FD200;
    u32 note = 0x70002000;
    Quad zero;
    u32 at;

    zero.lo = 0;
    zero.hi = 0;
    for (at = 0x70002000; at != 0x70002300; at += 32) {
        store_quad(at, zero);
        store_quad(at + 16, zero);
    }

    for (;;) {
        s32 flags;
        u32 entry;
        u32 side;
        u32 pixels;
        s32 level;

        note += 4;
        if (flag == end) {
            break;
        }
        flags = *(s8 *)flag;
        flag++;
        entry = *texture;
        texture++;
        if (flags == 0) {
            continue;
        }
        side = entry >> 28;
        pixels = (entry << 4) >> 4;

        /* Level 0 (only with flag bit 1), then level 1. */
        for (level = (flags & 2) ? 0 : 1; level < 2; level++) {
            u32 size;
            u32 quads;

            store_quad(packet, head0);
            store_quad(packet + 16, head1);
            store_quad(packet + 32, head2);
            store_quad(packet + 48, head3);
            store_quad(packet + 64, zero);
            store_quad(packet + 80, head5);
            if (level == 1) {
                side--;
            }
            *(u32 *)(packet + 72) = 0x53;
            *(u16 *)(packet + 36) = block;
            if ((s32)(side - 6) > 0) {
                *(u8 *)(packet + 38) = 1 << ((side - 6) & 31);
            }
            size = 1 << (side & 31);
            *(u32 *)(packet + 48) = size;
            *(u32 *)(packet + 52) = size;
            size <<= side & 31;
            if (level == 1) {
                /* The half-size pixels follow the full-size ones. */
                pixels += size << 2;
            }
            quads = size >> 4;
            *(u32 *)(packet + 80) = 0x8000 + quads;
            store_quad(packet + 96, zero);
            *(u32 *)(packet + 100) = pixels;
            *(u32 *)(packet + 96) = 0x30000000 + quads;
            *(u16 *)(note - 4 + level * 2) = block;
            block += quads >> 4;
            *(u32 *)(packet + 108) = 0x50000000 + quads;
            if ((s32)(block + 0xFFFFC005) > 0) {
                /* No room: this packet is left out of the list. */
                goto done;
            }
            packet += 112;
        }
    }

done:
    D_001DA050 = packet;
    SPR_FROM_MADR = (u32)D_002FD500;
    SPR_FROM_SADR = 0x2000;
    SPR_FROM_QWC = 0x30;
    SPR_FROM_CHCR = 0x100;

    return block << 8;
}
