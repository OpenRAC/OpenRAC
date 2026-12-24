/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's particle pool of the boot program (hand-written assembly in
 * src/boot_elf/text/3CD4C0.c), in C: allocate, free and update. Particles are 0x40 bytes; byte 0
 * is the type, byte 1 the flags (negative: free). A bitmap has one bit per used slot. Written from
 * what the instructions do and in their order; handdiff.py checks each against hostgen's
 * translation of the retail routine. */
#include "common.h"
#include "vu0.h"

#define PARTICLE_COUNT 0x800
#define PARTICLE_SIZE 0x40

extern u8 *D_001DA5C0;  /* the particles */
extern s32 D_001DA5C4;  /* where the search for a free slot starts */
extern s32 D_001DA5C8;  /* the highest used slot */
extern s32 D_001DA5CC;  /* how many are used */
extern u64 D_001DA5D8;  /* where the update keeps its return address */
extern u8 *D_001DA5E0;  /* the update's next particle */
extern u8 *D_001DA5E4;  /* the update's end */
extern u8 D_002FC640[]; /* the used bitmap, then a second one 0x100 bytes on */
extern void (*D_002FCC40[])(u8 *);

/* Takes a free slot, clears it and gives it the type; null when the pool is full. */
void *func_003CD4C0(s32 type) {
    s32 slot = D_001DA5C4;
    u8 *bitmap = D_002FC640;
    s32 high = D_001DA5C8;
    u8 *pool;
    u8 *particle;
    s32 next;
    s32 count;

    pool = D_001DA5C0;

    if (slot >= PARTICLE_COUNT) {
        return 0;
    }

    bitmap[(u32)slot >> 3] |= 1 << (slot & 7);
    next = slot + 1;

    /* The next free slot: below the highest used one, searched from the start of its byte. */
    if (slot - high <= 0) {
        u32 byte = (u32)next >> 3;

        next = byte << 3;

        while (next < PARTICLE_COUNT) {
            u8 used = bitmap[byte];
            u32 mask = 1;

            while ((mask & 0xFF) != 0 && (used & mask) != 0) {
                mask <<= 1;
                next++;
            }

            if ((mask & 0xFF) != 0) {
                break;
            }

            byte++;
        }
    }

    D_001DA5C4 = next;
    high = high > slot ? high : slot;
    count = D_001DA5CC;
    D_001DA5C8 = high;
    D_001DA5CC = count + 1;

    particle = pool + slot * PARTICLE_SIZE;
    qzero((u32)particle & ~15);
    qzero(((u32)particle + 0x10) & ~15);
    qzero(((u32)particle + 0x20) & ~15);
    qzero(((u32)particle + 0x30) & ~15);
    particle[0] = type;
    return particle;
}

/* Frees a particle, and finds the new highest used slot when it was the highest. */
void func_003CD608(s32 addr) {
    u8 *particle = (u8 *)addr;
    u8 *pool = D_001DA5C0;
    u8 *bitmap = D_002FC640;
    s32 hint = D_001DA5C4;
    s32 high = D_001DA5C8;
    u32 slot = (u32)(particle - pool) >> 6;
    u8 flags = particle[1];

    D_001DA5CC = D_001DA5CC - 1;

    if (flags & 0x40) {
        bitmap[0x100 + (slot >> 3)] &= (1 << (slot & 7)) ^ 0xFF;
    }

    bitmap[slot >> 3] &= (1 << (slot & 7)) ^ 0xFF;

    if (slot == high) {
        high--;

        /* Down to the next used slot, one byte of the bitmap at a time. */
        if (high >= 0) {
            u32 byte = (u32)high >> 3;
            u32 mask = 1 << (high & 7);

            for (;;) {
                u8 used = bitmap[byte];

                while (mask != 0 && (used & mask) == 0) {
                    mask >>= 1;
                    high--;
                }

                if (mask != 0) {
                    break;
                }

                byte--;

                if (high < 0) {
                    break;
                }

                mask = 0x80;
            }
        }

        D_001DA5C8 = high;
    }

    particle[1] = 0x80;
    D_001DA5C4 = hint < (s32)slot ? hint : (s32)slot;
}

/* Calls each used particle's update by its type. An update may move the next particle and the end
 * (D_001DA5E0, D_001DA5E4). The port has no return address to keep: hostgen's translation stores 0
 * there. An update is called with the particle; the next particle and the end go along in a2 and
 * a3, as retail leaves them. */
void func_003CD708(void) {
    u8 *particle;
    u8 *end;

    D_001DA5D8 = 0;
    end = (u8 *)((((u32)D_001DA5C8 + 1) << 6) + (u32)D_001DA5C0);
    particle = D_001DA5C0;
    D_001DA5E4 = end;

    for (;;) {
        s8 flags = particle[1];
        u8 type = particle[0];

        if (particle == end) {
            break;
        }

        particle += PARTICLE_SIZE;

        if (flags < 0) {
            continue;
        }

        D_001DA5E0 = particle;
        ((void (*)(u8 *, s32, u8 *, u8 *))D_002FCC40[type])(particle - PARTICLE_SIZE, 0, particle, end);
        particle = D_001DA5E0;
        end = D_001DA5E4;
    }
}
