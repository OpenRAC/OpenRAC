/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's upload list of the textures in use, of the boot program: hand-written assembly
 * (ASM_FUNC in src/boot_elf/text/3DF348.c), in C. handdiff.py checks it against hostgen's
 * translation of the retail routine. */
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
extern s32 D_001DA744;  /* how many objects */
extern s32 D_001DA75C;  /* how many textures */
extern s32 D_003062C0[]; /* per object: twice this is compared with the scratchpad's distance */
extern s32 D_003063C0[]; /* the objects seen, ended by -1 */
extern u8 D_003068C0[];  /* per object: 16 texture numbers, ended by 0xFF */
extern u32 D_00305AC0[]; /* per texture: address, log2 of the side in the top four bits */
extern u32 D_00305EC0[]; /* per texture: the video memory blocks it went to */

/* sq: the whole quadword the address lies in. */
static void store_quad(u32 at, Quad q) {
    *(Quad *)(at & ~15) = q;
}

/* Flags in the scratchpad the textures of every object in range (bit 1 also for the near ones),
 * then appends their upload packets. Stops when video memory is full. Returns the next free block,
 * times 256. */
s32 func_003E0C20(s32 address) {
    u32 *distance = (u32 *)0x70003100;
    s32 *range = D_003062C0;
    s32 *seen = D_003063C0;
    u32 list = (u32)D_003068C0;
    s32 count = D_001DA744;
    u32 packet = D_001DA050;
    u32 block = (u32)address >> 8;
    Quad head0;
    Quad head1;
    Quad head2;
    Quad head3;
    Quad head5;
    Quad zero;
    u32 flag;
    u32 end;
    u32 *texture;
    u32 note;
    s32 i;
    u32 at;

    zero.lo = 0;
    zero.hi = 0;
    for (at = 0x70003600; at != 0x70003700; at += 32) {
        store_quad(at, zero);
        store_quad(at + 16, zero);
    }

    for (i = 0; i != count; i++) {
        s32 d = *distance;
        s32 r = *range;
        u32 names;
        u32 bits;

        distance++;
        range++;
        list += 16;
        if (d == 0x7FFFFFFF) {
            continue;
        }
        *seen = i;
        if ((s32)(((u32)r << 1) - d) <= 0) {
            continue;
        }
        bits = (s32)((u32)r - d) <= 0 ? 1 : 3;
        seen++;
        for (names = list - 16; *(u8 *)names != 0xFF; names++) {
            u8 *mark = (u8 *)(0x70003600 + *(u8 *)names);

            *mark = *mark | bits;
        }
    }
    *seen = -1;

    head0 = *(Quad *)((u32)&D_001D75D0 & ~15);
    head1 = *(Quad *)((u32)&D_001D75E0 & ~15);
    head2 = *(Quad *)((u32)&D_001D75F0 & ~15);
    head3 = *(Quad *)((u32)&D_001D7600 & ~15);
    head5 = *(Quad *)((u32)&D_001D7610 & ~15);
    note = (u32)D_00305EC0;
    texture = D_00305AC0;
    flag = 0x70003600;
    end = D_001DA75C + 0x70003600;

    while (flag != end) {
        s32 flags = *(u8 *)flag;
        u32 entry;
        u32 side;
        u32 pixels;
        s32 level;

        flag++;
        entry = *texture;
        texture++;
        *(u32 *)note = 0;
        note += 4;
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

    return block << 8;
}
