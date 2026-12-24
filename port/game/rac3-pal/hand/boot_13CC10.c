/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's small core routines of the boot program, in C: hand-written assembly in the
 * decompilation (ASM_FUNC in src/boot_elf/core/13CC10.c). They are the random number generator
 * (set the seed, take the next number) and the handler that counts the overflows of timer 1.
 * Each function was written from what the routine's instructions do; handdiff.py checks it
 * against hostgen's translation of the retail routine. */
#include "common.h"

/* Timer 1's count register. */
#define T1_COUNT (*(volatile u32 *)0x10000800)

extern s32 D_001D4D80; /* the random seed */
extern u64 D_001D4AC0; /* timer 1's base time */
extern u64 D_001D4AC8; /* timer 1's overflow count */
extern u64 D_001D4AD0; /* the base time plus the count at the last overflow */

/* Sets the random seed. */
void func_0013D3D0(s32 seed) {
    D_001D4D80 = seed;
}

/* Steps the seed (the usual linear congruential generator) and returns 15 bits of it. */
s32 func_0013D3E0(void) {
    u32 seed = (u32)D_001D4D80 * 0x343FD + 0x269EC3;

    D_001D4D80 = seed;
    return (seed >> 16) & 0x7FFF;
}

/* Counts one overflow of timer 1 and saves the time it happened. */
void func_0013D208(void) {
    u64 base;

    D_001D4AC8 = D_001D4AC8 + 1;
    base = D_001D4AC0;
    D_001D4AD0 = base + T1_COUNT;
}
