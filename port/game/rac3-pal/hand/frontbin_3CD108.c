/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's effect records of the front end, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/frontbin/3CD108.c). Records of 64 bytes are taken from a pool,
 * with one "used" bit each in a bitmap, updated once a frame through a table of handlers by type,
 * and given back. Each function was written from what the routine's instructions do, in the same
 * order. */
#include "common.h"
#include "vu0.h"

#define POOL_SIZE 2048

/* The bitmap of used records; a second one follows it for records with flag 0x40. */
#define USED ((u8*)0x002FC640)
#define USED_FLAGGED (USED + 0x100)
#define HANDLERS ((u32*)0x002FCC40)

typedef struct {
    u32 next;
    u32 end;
} Walk;

extern u32 D_001DA5C0; /* the pool's address */
extern s32 D_001DA5C4; /* no record below this index is free */
extern s32 D_001DA5C8; /* the highest used index */
extern s32 D_001DA5CC; /* the number of used records */
extern u64 D_001DA5D8; /* the update's saved return address */
extern Walk D_001DA5E0; /* where the update is */

/* The first index without a used bit, searching from the byte that holds `from`. */
static inline s32 first_free(s32 from) {
    u32 byte = (u32)from >> 3;
    s32 index = byte << 3;

    while (index - POOL_SIZE < 0) {
        u32 bits = USED[byte];
        u32 mask;

        for (mask = 1; mask < 0x100; mask <<= 1) {
            if (!(bits & mask)) {
                return index;
            }
            index++;
        }
        byte++;
    }

    return index;
}

/* Takes the record at the free index, clears it and sets its type. Returns its address, or 0 when
 * the pool is full. */
s32 func_003CD108(s32 type) {
    s32 index = D_001DA5C4;
    s32 high = D_001DA5C8;
    u32 pool;
    u32 record;
    s32 next;
    s32 i;

    if ((s32)((u32)index - POOL_SIZE) >= 0) {
        return 0;
    }

    pool = D_001DA5C0;
    USED[(u32)index >> 3] |= 1 << (index & 7);
    next = (u32)index + 1;
    if ((s32)((u32)index - (u32)high) <= 0) {
        next = first_free(next);
    }

    D_001DA5C4 = next;
    if (index > high) {
        high = index;
    }
    D_001DA5C8 = high;
    D_001DA5CC = D_001DA5CC + 1;

    record = ((u32)index << 6) + pool;
    for (i = 0; i < 64; i += 16) {
        qzero((void*)((record + i) & ~15u));
    }
    *(u8*)record = type;

    return record;
}

/* Gives a record back. v0 is left holding the last bit mask used; callers ignore it. */
u32 func_003CD250(u8* record) {
    u32 pool = D_001DA5C0;
    s32 lowest = D_001DA5C4;
    s32 high = D_001DA5C8;
    u32 index = ((u32)record - pool) >> 6;
    u32 flags = record[1];
    u32 mask;

    D_001DA5CC = D_001DA5CC - 1;
    if (flags & 0x40) {
        USED_FLAGGED[index >> 3] &= 0xFF ^ (1 << (index & 7));
    }
    mask = 0xFF ^ (1 << (index & 7));
    USED[index >> 3] &= mask;

    /* The highest record was given back: walk down to the next used one, or -1. */
    if ((s32)index == high) {
        high = (u32)high - 1;
        if (high >= 0) {
            u32 byte = (u32)high >> 3;
            u32 bits = USED[byte];

            mask = 1 << (high & 7);
            for (;;) {
                u32 used = bits & mask;

                mask >>= 1;
                if (used) {
                    break;
                }
                high--;
                if (mask) {
                    continue;
                }
                byte--;
                if (high < 0) {
                    break;
                }
                bits = USED[byte];
                mask = 0x80;
            }
        }
        D_001DA5C8 = high;
    }

    record[1] = 0x80;
    D_001DA5C4 = lowest < (s32)index ? lowest : (s32)index;

    return mask;
}

/* Runs the handler of every live record up to the highest used one. Returns the type byte of the
 * record past the last, as v0 is left. */
s32 func_003CD350(void) {
    u8* record;
    u8* end;

    /* The assembly keeps ra here; nothing but its own return reads it. */
    D_001DA5D8 = 0;

    record = (u8*)D_001DA5C0;
    end = (u8*)(((u32)(D_001DA5C8 + 1) << 6) + (u32)record);
    D_001DA5E0.end = (u32)end;

    for (;;) {
        s32 flags = (s8)record[1];
        u8 type = record[0];

        if (record == end) {
            return type;
        }
        record += 64;
        if (flags >= 0) {
            D_001DA5E0.next = (u32)record;
            ((void (*)(u8*))HANDLERS[type])(record - 64);
            record = (u8*)D_001DA5E0.next;
            end = (u8*)D_001DA5E0.end;
        }
    }
}
