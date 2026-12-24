/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's VIF packet builder of frontbin (the front end's program), in C: hand-written
 * assembly in the decompilation (ASM_FUNC in src/frontbin/3D2DA0.c). Written from what the
 * routine's instructions do, with the same accesses in the same order; handdiff.py checks it
 * against hostgen's translation of the retail routine. */
#include "common.h"

/* A 128-bit quadword, as lq and sq move it. */
typedef struct {
    u64 lo, hi;
} Quad;

extern u32 D_001DA050;   /* where the next packet is written */
extern Quad D_00335D20[5]; /* the packet's opening quadwords */
extern Quad D_001D7EE0;  /* header of the 8-byte array */
extern Quad D_001D7F00;  /* header of the 4-byte array */
extern Quad D_001D7F20;  /* header of the 12-byte array */

static void put_quad(u32 at, const Quad* q) {
    *(Quad*)(at & ~15u) = *q;
}

static void put_word(u32 at, u32 value) {
    *(u32*)(at & ~3u) = value;
}

static void or_word(u32 at, u32 value) {
    *(u32*)(at & ~3u) = *(u32*)(at & ~3u) | value;
}

/* Fills with zero words up to the next quadword. */
static u32 pad_quad(u32 at) {
    while (at & 15) {
        put_word(at, 0);
        at += 4;
    }
    return at;
}

/* Appends the packet that unpacks `count` entries of three arrays and starts the microprogram
 * (the entry chosen by bit 0 of `flag`). Each array is copied at least once. Returns the address of
 * the write pointer. */
s32 func_003D3A24(u32 count, u32* triples, u32* words, u64* pairs, u32 flag) {
    u32 program = ((flag & 1) << 1) + 0xC;
    u32 start = D_001DA050;
    u32 at = start;
    u32 high = count << 16;
    u32 i;

    for (i = 0; i < 5; i++) {
        put_quad(at, &D_00335D20[i]);
        at += 16;
    }
    or_word(at - 0x40, count);

    put_quad(at, &D_001D7EE0);
    at += 16;
    or_word(at - 4, high);
    i = count;
    do {
        *(u64*)(at & ~7u) = *(u64*)((u32)pairs & ~7u);
        pairs++;
        at += 8;
    } while (--i != 0);
    at = pad_quad(at);

    put_quad(at, &D_001D7F00);
    at += 16;
    or_word(at - 4, high);
    i = count;
    do {
        put_word(at, *(u32*)((u32)words & ~3u));
        words++;
        at += 4;
    } while (--i != 0);
    at = pad_quad(at);

    put_quad(at, &D_001D7F20);
    at += 16;
    or_word(at - 4, high);
    i = count;
    do {
        put_word(at, *(u32*)((u32)triples & ~3u));
        put_word(at + 4, *(u32*)(((u32)triples + 4) & ~3u));
        put_word(at + 8, *(u32*)(((u32)triples + 8) & ~3u));
        triples += 3;
        at += 12;
    } while (--i != 0);
    at = pad_quad(at);

    put_word(at, 0x15000000 | program); /* VIF MSCALF */
    put_word(at + 4, 0x11000000);       /* VIF FLUSH */
    *(u64*)((at + 8) & ~7u) = 0;
    at += 16;

    or_word(start, ((s32)(at - start) >> 4) - 1);
    D_001DA050 = at;

    return (s32)&D_001DA050;
}
