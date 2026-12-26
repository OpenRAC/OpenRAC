/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The port's ee_helpers.h (hostgen.trial.json "headers": found before the decompilation's own). The
 * decompilation's header writes these helpers as inline assembly for the console's compiler; here
 * each has the same name and parameters and does in C what its instructions do. */
#ifndef EE_HELPERS_H
#define EE_HELPERS_H

typedef unsigned int u128 __attribute__((mode(TI)));

/* Waits until earlier loads and stores have completed: hostgen writes it as a compiler barrier. */
static __inline__ void CpuSync(void) {
    __asm__ __volatile__("sync");
}

/* Packs a DMA tag. The instructions shift the low 64 bits only, so w3 and w2 are shifted out again:
 * bits 0 to 63 are w1 and w0, and w0's register carries its sign into the upper half as on the
 * console. Bits 64 to 127 keep what the register held before, which nothing sets: 0 here. In a tag
 * they are two VIF codes, and 0 is a VIF NOP. */
static __inline__ u128 qpack(unsigned int w3, unsigned int w2, unsigned int w1, unsigned int w0) {
    unsigned long long low =
        ((unsigned long long)w1 << 32) | (unsigned long long)(long long)(int)w0;

    (void)w3;
    (void)w2;
    return (u128)low;
}

#endif
