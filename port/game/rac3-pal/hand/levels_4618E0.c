/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's particle allocation of the levels' shared code (hand-written assembly in
 * src/levels/shared/L01_004618D8.c), in C: the boot program's (boot_3CD4C0.c) at the levels'
 * addresses. handdiff.py checks it against hostgen's translation of the retail routine. */
#include "common.h"
#include "vu0.h"

#define PARTICLE_COUNT 0x800
#define PARTICLE_SIZE 0x40

extern u8 *D_L01_001E0278;  /* the particles */
extern s32 D_L01_001E027C;  /* where the search for a free slot starts */
extern s32 D_L01_001E0280;  /* the highest used slot */
extern s32 D_L01_001E0284;  /* how many are used */
extern u8 D_L01_00220840[]; /* the used bitmap */

/* Takes a free slot, clears it and gives it the type; null when the pool is full. */
void *func_L01_004618E0(s32 type) {
    s32 slot = D_L01_001E027C;
    u8 *bitmap = D_L01_00220840;
    s32 high = D_L01_001E0280;
    u8 *pool;
    u8 *particle;
    s32 next;
    s32 count;

    pool = D_L01_001E0278;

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

    D_L01_001E027C = next;
    high = high > slot ? high : slot;
    count = D_L01_001E0284;
    D_L01_001E0280 = high;
    D_L01_001E0284 = count + 1;

    particle = pool + slot * PARTICLE_SIZE;
    qzero((u32)particle & ~15);
    qzero(((u32)particle + 0x10) & ~15);
    qzero(((u32)particle + 0x20) & ~15);
    qzero(((u32)particle + 0x30) & ~15);
    particle[0] = type;
    return particle;
}
