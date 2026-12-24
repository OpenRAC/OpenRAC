/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture upload list builder of frontbin (the front end's program), in C:
 * hand-written assembly in the decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). Written from
 * what the routine's instructions do, with its memory accesses in order; handdiff.py checks it
 * against hostgen's translation of the retail routine. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

extern s32 D_001DA480;    /* the number of entries to mark */
extern s32 D_001DA48C;    /* the number of textures */
extern u8 *D_001DA050;    /* the end of the packet being built */
extern Quad D_001D75D0[]; /* the five quadwords every upload starts with */

extern s32 D_002DDC30[]; /* the far end of each entry */
extern s32 D_002DDFF0[]; /* the numbers of the entries used, then -1 */
extern u8 D_002DE3B0[];  /* 16 texture numbers for each entry, ended by 255 */
extern u32 D_002DD430[]; /* each texture: its size's exponent above its address */
extern u16 D_002DD830[]; /* where each texture's two levels were put */

static void put_quad(u8 *at, Quad q) {
    *(Quad *)((u32)at & ~15) = q;
}

static void put_word(u8 *at, u32 v) {
    *(u32 *)((u32)at & ~3) = v;
}

/* Writes one level's upload (0x70 bytes) at `out`: a square of side 1 << `size` of the image at
 * `image`, to `dest` in texture memory. Returns the blocks it took. */
static u32 put_upload(u8 *out, u32 dest, u32 size, u32 image) {
    Quad zero = {{0, 0, 0, 0}};
    u32 side;
    u32 quads;

    put_word(out + 72, 0x53);
    *(u16 *)((u32)(out + 36) & ~1) = dest;
    if ((s32)(size - 6) > 0) {
        out[38] = 1u << ((size - 6) & 31);
    }
    side = 1u << (size & 31);
    put_word(out + 48, side);
    put_word(out + 52, side);
    quads = (side << (size & 31)) >> 4;
    put_word(out + 80, 0x8000 + quads);
    put_quad(out + 96, zero);
    put_word(out + 100, image);
    put_word(out + 96, 0x30000000 + quads);
    put_word(out + 108, 0x50000000 + quads);
    return quads >> 4;
}

/* The template at the start of an upload. */
static void put_start(u8 *out, const Quad *start) {
    Quad zero = {{0, 0, 0, 0}};

    put_quad(out, start[0]);
    put_quad(out + 16, start[1]);
    put_quad(out + 32, start[2]);
    put_quad(out + 48, start[3]);
    put_quad(out + 64, zero);
    put_quad(out + 80, start[4]);
}

/* Marks the textures the entries need, then adds the upload of each to the packet, placing them
 * from `address` on. Returns the address after the last one. */
s32 func_003CB050(u32 address) {
    u8 *needs = (u8 *)0x70003E00;
    s32 *near_end = (s32 *)0x70003A00;
    s32 *far_end = D_002DDC30;
    s32 *used = D_002DDFF0;
    u8 *lists = D_002DE3B0;
    s32 entries = D_001DA480;
    u8 *out = D_001DA050;
    u32 block = address >> 8;
    s32 i = 0;
    Quad zero = {{0, 0, 0, 0}};
    Quad start[5];
    u16 *places;
    u32 *textures;
    u8 *need;
    u8 *last;
    u32 at;

    for (at = 0; at < 0x100; at += 64) {
        put_quad(needs + at, zero);
        put_quad(needs + at + 16, zero);
        put_quad(needs + at + 32, zero);
        put_quad(needs + at + 48, zero);
    }

    /* Mark what each entry's textures need: bit 1 too for an entry that comes near. */
    while (i != entries) {
        s32 near_side;
        s32 far_side;
        u32 marks;
        u8 *list;

        i++;
        near_side = *near_end++;
        far_side = *far_end++;
        lists += 16;
        if (near_side == 0x40000000) {
            continue;
        }
        *used = i - 1;
        if ((s32)(((u32)far_side << 1) - (u32)near_side) <= 0) {
            continue;
        }
        marks = (s32)((u32)far_side - (u32)near_side) <= 0 ? 1 : 3;
        used++;
        list = lists - 16;
        for (;;) {
            u32 texture = *list++;

            if (texture == 255) {
                break;
            }
            needs[texture] = needs[texture] | marks;
        }
    }
    *used = -1;

    for (i = 0; i < 5; i++) {
        start[i] = *(Quad *)((u32)&D_001D75D0[i] & ~15);
    }
    places = D_002DD830;
    textures = D_002DD430;
    need = needs;
    last = needs + D_001DA48C;

    for (;;) {
        u32 marks = *need;
        u32 texture;
        u32 size;
        u32 image;

        if (need == last) {
            break;
        }
        need++;
        texture = *textures++;
        *(u32 *)places = 0;
        places += 2;
        if (marks == 0) {
            continue;
        }
        size = texture >> 28;
        image = (texture << 4) >> 4;

        /* The full-size level, for a near texture. */
        if (marks & 2) {
            u32 used_blocks;

            put_start(out, start);
            used_blocks = put_upload(out, block, size, image);
            places[-2] = block;
            block += used_blocks;
            if ((s32)(block - 0x3FFB) > 0) {
                break;
            }
            out += 0x70;
        }

        /* The half-size level, stored after the full one. */
        put_start(out, start);
        size--;
        image += ((1u << (size & 31)) << (size & 31)) << 2;
        at = put_upload(out, block, size, image);
        places[-1] = block;
        block += at;
        if ((s32)(block - 0x3FFB) > 0) {
            break;
        }
        out += 0x70;
    }

    D_001DA050 = out;
    return (s32)(block << 8);
}
