/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's block list routines of frontbin (the front end's program), in C: hand-written assembly in
 * the decompilation (ASM_FUNC in src/frontbin/3C6FB0.c). One reads three bytes of a record. The
 * others allocate and free runs of 64-byte blocks, keeping a list of used entries in the order of
 * their blocks. Written
 * from what the routines' instructions do; handdiff.py checks each against hostgen's translation
 * of the retail routine. */
#include "common.h"

/* An entry is one word: bits 20-31 are the next entry's place, in words from the table (negative
 * at the end of the list), and bits 8-19 are the number of the entry's block. */
extern u8 *D_001DA4B0;  /* the first block */
extern u32 *D_001DA4BC; /* the entry table */
extern u32 *D_001DA4C0; /* the first used entry */
extern u32 *D_001DA4C4; /* the last used entry */
extern s32 D_001DA4C8;  /* the address of the lowest free entry */
extern s32 D_001DA4B4;  /* how many blocks there are */
extern u32 *D_001DA4CC; /* the end of the entry table */

/* Gives the three bytes at offsets 0x3C to 0x3E of a record. */
s32 func_003C6FB0(u8 *record, s32 *a, s32 *b, s32 *c) {
    u64 pair = *(u64 *)((u32)(record + 56) & ~7);
    u32 first = (u32)(pair >> 32) & 0xFF;
    u32 second = (u32)(pair >> 40) & 0xFF;
    u32 third = (u32)(pair >> 48) & 0xFF;

    *a = first;
    *b = second;
    *c = third;
    return (s32)second;
}

/* Frees the block at `block`. */
s32 func_003C7480(u8 *block) {
    u32 *head = D_001DA4C0;
    u32 *tail = D_001DA4C4;
    s32 lowest = D_001DA4C8;
    u32 *table = D_001DA4BC;
    u32 index = (u32)(block - D_001DA4B0) >> 6;
    u32 *entry = head;
    u32 *before = 0;
    u32 word = *entry;
    u32 id;
    u32 result;

    /* Walk the used list to the block's entry. */
    for (;;) {
        s32 next;

        id = (word >> 8) & 0xFFF;
        next = (s32)((u32)((s32)word >> 20) << 2);
        if (id == index) {
            break;
        }
        before = entry;
        entry = (u32 *)((u8 *)table + next);
        word = *entry;
        /* The block is not in the list: the console stops here (break). */
        if (next < 0) {
            return id;
        }
    }

    *entry = 0;
    D_001DA4C8 = lowest < (s32)(u32)entry ? lowest : (s32)(u32)entry;

    /* The only entry: the list is now empty. */
    if (head == tail) {
        D_001DA4C0 = 0;
        D_001DA4C4 = 0;
        D_001DA4C8 = (s32)(u32)table;
        return id;
    }

    /* The first entry: the list now starts at its next one. */
    if (head == entry) {
        result = (word >> 18) + (u32)table;
        D_001DA4C0 = (u32 *)result;
        return (s32)result;
    }

    /* Link the entry before to the next one. */
    result = (word >> 20) << 20;
    *before = ((*before << 12) >> 12) | result;
    if (tail == entry) {
        D_001DA4C4 = before;
    }
    return (s32)result;
}

/* Allocates enough blocks for `size` bytes and returns the first one's address, or 0 when there
 * is no free entry or no room. */
s32 func_003C7310(u32 size) {
    u32 count = (size + 63) >> 6;
    u32 *head = D_001DA4C0;
    u32 *tail = D_001DA4C4;
    u32 *slot = (u32 *)D_001DA4C8;
    u32 *end = D_001DA4CC;
    u32 *table = D_001DA4BC;
    u8 *blocks;
    u32 *entry;
    u32 *before = 0;
    u32 free_from = 0; /* the first block after the entry before */
    u32 start;
    u32 word;
    s32 result;

    if (slot == end) {
        return 0;
    }
    blocks = D_001DA4B0;

    /* No entry yet: take the table's first. */
    if (head == 0) {
        *table = 0xFFF00000 | count;
        D_001DA4C0 = table;
        D_001DA4C4 = table;
        D_001DA4C8 = (s32)(table + 1);
        return (s32)blocks;
    }

    /* Look for the first gap in front of a used entry that is large enough. */
    entry = head;
    for (;;) {
        u32 id;
        s32 gap;
        s32 next;

        word = *entry;
        start = free_from;
        id = (word >> 8) & 0xFFF;
        gap = (s32)(id - (free_from + count));
        free_from = (word & 0xFF) + id;
        if (gap >= 0) {
            break;
        }
        before = entry;
        next = (s32)((u32)((s32)word >> 20) << 2);
        entry = (u32 *)((u8 *)table + next);

        /* The list ends here: put the new entry after its last one. */
        if (next < 0) {
            u32 link;

            if ((s32)((u32)D_001DA4B4 - (free_from + count)) < 0) {
                return 0;
            }
            link = (word << 12) >> 12;
            *tail = link | ((u32)((u8 *)slot - (u8 *)table) << 18);
            D_001DA4C4 = slot;
            *slot = count | (free_from << 8) | 0xFFF00000;
            result = (s32)((free_from << 6) + (u32)blocks);
            goto next_slot;
        }
    }

    /* Put the new entry in front of `entry`. */
    *slot = count | (start << 8) | (((u32)((u8 *)entry - (u8 *)table) >> 2) << 20);
    if (before != 0) {
        u32 link = (*before << 12) >> 12;

        *before = link | ((u32)((u8 *)slot - (u8 *)table) << 18);
    } else {
        D_001DA4C0 = slot;
    }
    result = (s32)((start << 6) + (u32)blocks);

next_slot:
    /* The next free entry: the first zero word after this one, or the table's end. */
    for (;;) {
        u32 value = slot[1];

        slot++;
        if (slot == end || value == 0) {
            break;
        }
    }
    D_001DA4C8 = (s32)slot;
    return result;
}
