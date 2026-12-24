/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's sphere query and texture upload list of the boot program, in C: hand-written VU0 assembly (ASM_FUNC in
 * src/boot_elf/text/3D0188.c). handdiff.py checks each against hostgen's
 * translation of the retail routine. */
#include "common.h"
#include "vu0.h"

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

extern u32 D_001DA660; /* the first of the 64-byte entries: a sphere, and four ids at +0x36 */
extern s32 D_001DA664; /* how many entries there are */

/* A VU0 result: a value with exponent 0 becomes a zero of the same sign. */
static float vu_result(float x) {
    union {
        float f;
        u32 u;
    } v;

    v.f = x;
    if ((v.u & 0x7F800000) == 0) {
        v.u &= 0x80000000;
    }

    return v.f;
}

/* Puts `id` in a free nibble (0xF) of each entry whose sphere overlaps `sphere`, and writes that
 * entry's index to `out`, until `out` reaches `end` or the entries run out. Returns where the next
 * index would go. */
u32 func_003D0C38(u32 out, u32 end, s32 id, void *sphere) {
    u32 entry = D_001DA660;
    s32 left = D_001DA664;
    vu0_v4 s = *(vu0_v4 *)((u32)sphere & ~15);
    s32 index = -1;

    s.x = vu_result(s.x * 1024.0f);
    s.y = vu_result(s.y * 1024.0f);
    s.z = vu_result(s.z * 1024.0f);
    s.w = vu_result(s.w * 1024.0f);

    while (left > 0) {
        vu0_v4 other = *(vu0_v4 *)(entry & ~15);
        u16 *ids = (u16 *)(entry + 0x36);
        float x;
        float y;
        float z;
        float reach;
        float sum;
        union {
            float f;
            s32 i;
        } gap;
        u32 held;
        u32 mask;
        s32 shift;

        entry += 64;
        x = vu_result(s.x - other.x);
        y = vu_result(s.y - other.y);
        z = vu_result(s.z - other.z);
        index++;
        reach = vu_result(s.w + other.w);
        left--;
        x = vu_result(x * x);
        y = vu_result(y * y);
        z = vu_result(z * z);
        reach = vu_result(reach * reach);
        sum = vu_result(y + x);
        sum = vu_result(sum + 1.0f * z);
        gap.f = vu_result(sum - 1.0f * reach);

        if (gap.i >= 0) {
            continue;
        }

        held = *ids;
        if (held == 0xFFFF) {
            mask = 0xFFF0;
            shift = 0;
        } else if ((held & 0xFFF0) == 0xFFF0) {
            mask = 0xFF0F;
            shift = 4;
        } else if ((held & 0xFF00) == 0xFF00) {
            mask = 0xF0FF;
            shift = 8;
        } else if ((held & 0xF000) == 0xF000) {
            mask = 0x0FFF;
            shift = 12;
        } else {
            continue;
        }

        *(u16 *)out = (u16)index;
        out += 2;
        *ids = (u16)((held & mask) | ((u32)id << shift));
        if (out == end) {
            break;
        }
    }

    return out;
}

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
s32 func_003D02F0(s32 address) {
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
