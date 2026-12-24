/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's image upload list of the boot program, in C: hand-written assembly (ASM_FUNC
 * in src/boot_elf/text/3A0580.c) that appends GIF packets to a DMA list. handdiff.py checks it
 * against hostgen's translation of the retail routine. */
#include "common.h"

typedef struct {
    u64 lo;
    u64 hi;
} Quad;

typedef struct {
    u32 image;      /* address of the pixels, 0 for none */
    u16 size;       /* log2 of the side */
    u16 block;      /* destination base pointer */
    u32 palette;    /* address of the palette, 0 for none */
    u16 layout;     /* low byte log2 of the width, high byte log2 of the height */
    u16 paletteBlock;
} Upload;

extern Quad D_001D75D0; /* the four quadwords every packet starts with */
extern Quad D_001D75E0;
extern Quad D_001D75F0;
extern Quad D_001D7600;
extern Quad D_001D7610; /* and its sixth */
extern s32 D_001D9BFC;  /* how many uploads */
extern u32 D_001DA050;  /* where the next packet goes */
extern Upload D_00225C00[];

/* sq: the whole quadword the address lies in. */
static void store_quad(u32 at, Quad q) {
    *(Quad *)(at & ~15) = q;
}

/* Appends the packets that send each entry's pixels and palette to video memory. */
void func_003A06E8(s32 unused) {
    Quad head0 = *(Quad *)((u32)&D_001D75D0 & ~15);
    Quad head1 = *(Quad *)((u32)&D_001D75E0 & ~15);
    Quad head2 = *(Quad *)((u32)&D_001D75F0 & ~15);
    Quad head3 = *(Quad *)((u32)&D_001D7600 & ~15);
    Quad head5 = *(Quad *)((u32)&D_001D7610 & ~15);
    s32 count = D_001D9BFC;
    Upload *upload = D_00225C00;
    u32 packet = D_001DA050;
    Quad zero;

    zero.lo = 0;
    zero.hi = 0;
    while (count != 0) {
        u32 address = upload->image;
        u32 size = upload->size;
        u32 block = upload->block;

        count--;
        if (address != 0) {
            u32 quads;

            store_quad(packet, head0);
            store_quad(packet + 16, head1);
            store_quad(packet + 32, head2);
            store_quad(packet + 48, head3);
            store_quad(packet + 64, zero);
            store_quad(packet + 80, head5);
            *(u32 *)(packet + 72) = 0x53;
            *(u8 *)(packet + 39) = size;
            size >>= 1;
            *(u16 *)(packet + 36) = block;
            *(u32 *)(packet + 48) = 16;
            quads = 0x40 >> (size & 31);
            *(u32 *)(packet + 52) = 16;
            *(u32 *)(packet + 80) = quads | 0x8000;
            store_quad(packet + 96, zero);
            *(u32 *)(packet + 100) = address;
            *(u32 *)(packet + 96) = 0x30000000 + quads;
            *(u32 *)(packet + 108) = 0x50000000 + quads;
            packet += 112;
        }

        address = upload->palette;
        size = upload->layout;
        if (address != 0 && size != 0) {
            u32 width;
            u32 height;
            u32 rows;
            u32 quads;

            store_quad(packet, head0);
            store_quad(packet + 16, head1);
            store_quad(packet + 32, head2);
            store_quad(packet + 48, head3);
            store_quad(packet + 64, zero);
            store_quad(packet + 80, head5);
            *(u32 *)(packet + 72) = 0x53;
            block = upload->paletteBlock;
            width = size & 0xFF;
            height = size >> 8;
            *(u16 *)(packet + 36) = block;
            if ((s32)(width - 6) > 0) {
                *(u8 *)(packet + 38) = 1 << ((width - 6) & 31);
            }
            rows = 1 << (height & 31);
            *(u32 *)(packet + 52) = rows;
            *(u32 *)(packet + 48) = 1 << (width & 31);
            quads = (rows << (width & 31)) >> 4;
            if (quads != 0) {
                *(u32 *)(packet + 80) = quads | 0x8000;
                store_quad(packet + 96, zero);
                *(u32 *)(packet + 100) = address;
                *(u32 *)(packet + 96) = 0x30000000 + quads;
                *(u32 *)(packet + 108) = 0x50000000 + quads;
                packet += 112;
            }
        }
        upload++;
    }
    D_001DA050 = packet;
}
