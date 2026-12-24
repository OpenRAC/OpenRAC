/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The voice codec's noise phases in the multiplayer program (hand-written assembly), in C. */
#include "common.h"

#define ONE_BITS 0x3F800000u /* the exponent VU0's random register always has: 1.0f to 2.0f */
#define FRACTION 0x007FFFFFu

/* VU0's random register mixed with *seed and moved on one step; the new number is the seed's next. */
static u32 next_random(u32 random, u32* seed) {
    random ^= *seed & FRACTION;
    random = (random << 1 ^ (random >> 4 & 1) ^ (random >> 22 & 1)) & FRACTION;
    *seed = random | ONE_BITS;
    return random;
}

/* A number from 1 to 2 as a phase from 0 to turn. */
static f32 phase_of(u32 bits, f32 turn) {
    union {
        u32 bits;
        f32 value;
    } number;

    number.bits = bits;
    return number.value * turn - turn;
}

/* Fills phases up to end with random phases below turn (a whole turn). seeds: four numbers from 1 to
 * 2, which the call moves on. One seed gives each phase in turn, but the four that share a quadword
 * are made at once; the phases before a quadword's start take their seeds before they move, the ones
 * after the last quadword's end once they have moved. */
void func_00185180(f32* phases, f32* end, u32* seeds, f32 turn) {
    f32* aligned = (f32*)(((u32)phases + 15) & ~15u);
    f32* last = (f32*)((u32)end & ~15u);
    u32 seed[4];
    u32 random;
    s32 at = 0;
    s32 i;

    for (i = 0; i < 4; i++) {
        seed[i] = seeds[i];
    }
    if (aligned < last) {
        random = seed[3] & FRACTION;
        for (; phases != aligned; phases++) {
            *phases = phase_of(seed[at], turn);
            random = next_random(random, &seed[at]);
            at = (at + 1) & 3;
        }
        for (; phases != last; phases += 4) {
            for (i = 0; i < 4; i++) {
                phases[i] = phase_of(seed[(at + i) & 3], turn);
            }
            for (i = 0; i < 4; i++) {
                random = next_random(random, &seed[(at + i) & 3]);
            }
        }
    }
    random = seed[(at + 3) & 3] & FRACTION;
    for (; phases < end; phases++) {
        random = next_random(random, &seed[at]);
        *phases = phase_of(seed[at], turn);
        at = (at + 1) & 3;
    }
    for (i = 0; i < 4; i++) {
        seeds[i] = seed[(at + i) & 3];
    }
}
