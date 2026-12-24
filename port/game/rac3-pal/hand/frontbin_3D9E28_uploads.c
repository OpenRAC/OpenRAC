/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's texture upload list of frontbin (the front end's program), in C: hand-written
 * assembly in the decompilation (ASM_FUNC in src/frontbin/3D9E28.c). It marks which entries of a
 * table the live objects use, then writes a GIF upload packet for each marked one. Written from
 * what the routine's instructions do, with the same accesses; handdiff.py checks it against
 * hostgen's translation of the retail routine. */
#include "common.h"

/* A 128-bit quadword, as lq and sq move it. */
typedef struct {
    u64 lo, hi;
} Quad;

extern u32 D_001DA700;      /* number of objects */
extern u32 D_001DA73C;      /* number of table entries */
extern u32 D_001DA050;      /* where the next packet is written */
extern Quad D_001D75D0[5];  /* the packet's template quadwords */
extern u32 D_00304CC0[];    /* per object: far distance */
extern u32 D_00304EC0[];    /* out: the objects in use, ended by -1 */
extern u8 D_003050C0[][16]; /* per object: the entries it uses, ended by 0xFF */
extern u32 D_003044C0[];    /* per entry: size (top 4 bits, log2) and address */
extern u16 D_003048C0[][2]; /* out, per entry: the two uploads' destinations */

#define SPR_DISTANCE ((u32*)0x70003000) /* per object: distance, 0x7FFFFFFF when unused */
#define SPR_USED ((u8*)0x70003E00)      /* per entry: 1 = used, 2 = near too */

static void put_quad(u32 at, Quad q) {
    *(Quad*)(at & ~15u) = q;
}

static void put_word(u32 at, u32 value) {
    *(u32*)(at & ~3u) = value;
}

/* The start of one upload packet: the template, the destination and the image's dimensions. */
static void put_header(u32 at, const Quad* head, u32 dest, s32 shift) {
    Quad zero = {0, 0};
    u32 side;

    put_quad(at, head[0]);
    put_quad(at + 16, head[1]);
    put_quad(at + 32, head[2]);
    put_quad(at + 48, head[3]);
    put_quad(at + 64, zero);
    put_quad(at + 80, head[4]);
    put_word(at + 72, 0x53);
    *(u16*)((at + 36) & ~1u) = dest;
    if (shift - 6 > 0) {
        *(u8*)(at + 38) = 1 << ((shift - 6) & 31);
    }
    side = 1u << (shift & 31);
    put_word(at + 48, side);
    put_word(at + 52, side);
}

/* The end of one upload packet: the image tag and the reference to `quads` quadwords at
 * `source`. */
static void put_data(u32 at, u32 source, u32 quads) {
    Quad zero = {0, 0};

    put_word(at + 80, 0x8000 + quads);
    put_quad(at + 96, zero);
    put_word(at + 100, source);
    put_word(at + 96, 0x30000000 + quads);
}

/* Builds the upload packets for the textures in use, the destinations starting at `base` >> 8.
 * Returns the end of the destinations used, shifted back. */
s32 func_003DCBF0(u32 base) {
    u32 count = D_001DA700;
    u32 dest = base >> 8;
    u32 at = D_001DA050;
    u32* out = D_00304EC0;
    u32 i, entry, end;
    Quad head[5];
    Quad zero = {0, 0};

    for (i = 0; i < 16; i++) {
        ((Quad*)SPR_USED)[i] = zero;
    }

    for (i = 0; i != count; i++) {
        s32 distance = SPR_DISTANCE[i];
        u32 limit = D_00304CC0[i];
        u8* list;
        u32 flag;

        if (distance == 0x7FFFFFFF) {
            continue;
        }
        *out = i;
        if ((s32)((limit << 1) - distance) <= 0) {
            continue;
        }
        flag = (s32)(limit - distance) <= 0 ? 1 : 3;
        out++;
        for (list = D_003050C0[i]; *list != 0xFF; list++) {
            SPR_USED[*list] |= flag;
        }
    }
    *out = -1;

    for (i = 0; i < 5; i++) {
        head[i] = D_001D75D0[i];
    }

    end = (u32)SPR_USED + D_001DA73C;
    for (entry = 0; (u32)SPR_USED + entry != end; entry++) {
        u32 flags = SPR_USED[entry];
        u32 word = D_003044C0[entry];
        u32 source = word & 0x0FFFFFFF;
        s32 shift = word >> 28;
        u32 area, quads;

        *(u32*)D_003048C0[entry] = 0;
        if (flags == 0) {
            continue;
        }

        /* The full size, only for a near texture. */
        if (flags & 2) {
            put_header(at, head, dest, shift);
            area = (1u << (shift & 31)) << (shift & 31);
            quads = area >> 4;
            put_data(at, source, quads);
            put_word(at + 108, 0x50000000 + quads);
            D_003048C0[entry][0] = dest;
            dest += quads >> 4;
            at += 0x70;
            if ((s32)(dest - 0x3FFB) > 0) {
                at -= 0x70;
                break;
            }
        }

        /* The half size, which follows it. */
        shift--;
        put_header(at, head, dest, shift);
        area = (1u << (shift & 31)) << (shift & 31);
        quads = area >> 4;
        put_data(at, source + (area << 2), quads);
        put_word(at + 108, 0x50000000 + quads);
        D_003048C0[entry][1] = dest;
        dest += quads >> 4;
        at += 0x70;
        if ((s32)(dest - 0x3FFB) > 0) {
            at -= 0x70;
            break;
        }
    }

    D_001DA050 = at;

    return dest << 8;
}
