/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's memmove of the boot program, in C: hand-written assembly in the decompilation
 * (ASM_FUNC in src/boot_elf/core/1194E8.c). Written from what the routine's instructions do, with
 * the same access sizes and order; handdiff.py checks it against hostgen's translation of the
 * retail routine. */
#include "common.h"

/* A 128-bit quadword, as lq and sq move it. */
typedef struct {
    u64 lo, hi;
} Quad;

/* Copies `size` bytes from `src` to `dst` and returns `dst`: backwards byte by byte when `dst`
 * overlaps the end of `src`, else forwards, in quadwords and doublewords where both are aligned. */
void* func_0011A160(void* dst, void* src, u32 size) {
    u8* d = (u8*)dst;
    u8* s = (u8*)src;

    if ((u32)s < (u32)d && (u32)d < (u32)s + size) {
        d += size;
        s += size;
        while (size != 0) {
            *--d = *--s;
            size--;
        }
        return dst;
    }

    if (size >= 32 && (((u32)s | (u32)d) & 15) == 0) {
        do {
            *(Quad*)d = *(Quad*)s;
            *(Quad*)(d + 16) = *(Quad*)(s + 16);
            d += 32;
            s += 32;
            size -= 32;
        } while (size >= 32);

        while (size >= 8) {
            *(u64*)d = *(u64*)s;
            d += 8;
            s += 8;
            size -= 8;
        }
    }

    while (size != 0) {
        *d++ = *s++;
        size--;
    }

    return dst;
}
