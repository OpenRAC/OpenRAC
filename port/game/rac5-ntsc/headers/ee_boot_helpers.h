/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The port's ee_boot_helpers.h (hostgen.trial.json "headers"): the decompilation's helpers for system
 * instructions, in C. The port has no interrupts (handlers run at set points) and no live $gp:
 * the register always holds the executable's _gp, the value translated code and the data use. */
#ifndef EE_BOOT_HELPERS_H
#define EE_BOOT_HELPERS_H

/* The executable's _gp (config/boot/symbols.tsv), hostgen.trial.json's "asm" "gp". */
#define RAC5_GP ((void*)0x01F300F0)

/* Waits for the pipeline: hostgen writes it as a compiler barrier. */
static __inline__ void CpuSyncP(void) {
    __asm__ __volatile__("sync.p");
}

/* Enables interrupts: the port has none to enable. */
static __inline__ void CpuEnableInt(void) {}

/* A copy of $gp. */
static __inline__ void* CpuGetGp(void) {
    return RAC5_GP;
}

/* $gp itself. */
static __inline__ void* CpuGp(void) {
    return RAC5_GP;
}

/* Sets $gp and returns the value before: it is the executable's before and after. */
static __inline__ void* CpuSwapGp(void* gp) {
    (void)gp;
    return RAC5_GP;
}

/* Stores $gp. */
static __inline__ void CpuStoreGp(void** target) {
    *target = RAC5_GP;
}

/* Loads $gp from memory and returns the value before. */
static __inline__ void* CpuLoadGp(void* const* source) {
    (void)source;
    return RAC5_GP;
}

/* Sets $gp. */
static __inline__ void CpuSetGp(void* gp) {
    (void)gp;
}

/* Counts the bits below the sign bit that are equal to it (plzcw). */
static __inline__ int plzcw_asm(int value) {
    unsigned int bits = value < 0 ? ~(unsigned int)value : (unsigned int)value;
    int count = 0;

    while (count < 31 && (bits & (0x40000000u >> count)) == 0) {
        count++;
    }
    return count;
}

#endif
