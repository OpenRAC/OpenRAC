/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's packet builder of the boot program's unit src/boot_elf/text/3D3158.c
 * (hand-written assembly), in C, written from what the instructions do and in their order;
 * handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"

typedef struct {
    u32 w[4];
} Quad;

extern u8 *D_001DA050;   /* where the next packet goes */
extern Quad D_00335D20[]; /* the packet's five header quadwords */
extern Quad D_001D7EE0;
extern Quad D_001D7F00;
extern Quad D_001D7F20;

static void copy_quad(u32 to, Quad *from) {
    *(Quad *)(to & ~15) = *(Quad *)((u32)from & ~15);
}

static void or_word(u32 at, u32 bits) {
    u32 *word = (u32 *)(at & ~3);

    *word |= bits;
}

static void store_word(u32 at, u32 value) {
    *(u32 *)(at & ~3) = value;
}

static u32 load_word(u32 at) {
    return *(u32 *)(at & ~3);
}

/* Zero words up to the next quadword boundary. */
static u32 pad(u32 at) {
    while (at & 15) {
        store_word(at, 0);
        at += 4;
    }

    return at;
}

/* Appends to D_001DA050 the packet for count entries: the header, then count 8-byte items, count
 * words and count 12-byte vectors, each block behind its own tag quadword, and the closing codes.
 * Bit 0 of flag picks the program (12 or 14). The first word takes the packet's length. count must
 * not be 0. */
void func_003D3DDC(s32 count, u8 *vectors, u8 *words, u8 *items, s32 flag) {
    u32 program = ((u32)(flag & 1) << 1) + 12;
    u32 start = (u32)D_001DA050;
    u32 at = start;
    u32 high = (u32)count << 16;
    u32 from;
    u32 left;
    s32 k;

    for (k = 0; k < 5; k++) {
        copy_quad(at, &D_00335D20[k]);
        at += 16;
    }

    or_word(at - 64, count);
    copy_quad(at, &D_001D7EE0);
    at += 16;
    or_word(at - 4, high);

    from = (u32)items;
    left = count;

    do {
        u64 item = *(u64 *)(from & ~7);

        left--;
        *(u64 *)(at & ~7) = item;
        from += 8;
        at += 8;
    } while (left != 0);

    at = pad(at);
    copy_quad(at, &D_001D7F00);
    at += 16;
    or_word(at - 4, high);

    from = (u32)words;
    left = count;

    do {
        u32 word = load_word(from);

        left--;
        store_word(at, word);
        from += 4;
        at += 4;
    } while (left != 0);

    at = pad(at);
    copy_quad(at, &D_001D7F20);
    at += 16;
    or_word(at - 4, high);

    from = (u32)vectors;
    left = count;

    do {
        left--;
        store_word(at, load_word(from));
        store_word(at + 4, load_word(from + 4));
        store_word(at + 8, load_word(from + 8));
        from += 12;
        at += 12;
    } while (left != 0);

    at = pad(at);
    store_word(at, 0x15000000 | program);
    store_word(at + 4, 0x11000000);
    *(u64 *)((at + 8) & ~7) = 0;
    at += 16;
    or_word(start, ((at - start) >> 4) - 1);
    D_001DA050 = (u8 *)at;
}
