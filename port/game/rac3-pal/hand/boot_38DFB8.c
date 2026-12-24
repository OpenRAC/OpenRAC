/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's hand-written routines of the boot program's unit src/boot_elf/text/38DFB8.c,
 * in C: a colour blend with VU0 and a run-length coder of a bit mask. Written from what the
 * instructions do and in their order; handdiff.py checks each against hostgen's translation of the
 * retail routine. */
#include "common.h"
#include "vu0.h"

#define MASK_BITS 0x40000

/* Blends two packed RGBA colours: a * (1 - t) + b * t, each byte truncated. VU0 keeps leftovers,
 * which its C callers do not read. */
u32 func_0038DFB8(s32 a, s32 b, f32 t) {
    f32 rest = 1.0f - t;
    u32 out = 0;
    s32 k;

    for (k = 0; k < 4; k++) {
        f32 from = (f32)((a >> (8 * k)) & 0xFF);
        f32 to = (f32)((b >> (8 * k)) & 0xFF);
        f32 acc = from * rest;
        f32 sum = acc + to * t;
        union {
            f32 f;
            u32 u;
        } word;

        word.f = cvtws_asm(sum);
        out |= (word.u & 0xFF) << (8 * k);
    }

    return out;
}

/* Writes the runs of equal bits of the mask to dst as bytes, starting with the run of ones. spans
 * is pairs of bytes (bits to skip, bits to take) and ends at bit MASK_BITS. A run stops at 127
 * until the first byte is written, then at 255 with a zero run after it. The first byte ends as
 * twice itself plus one. Returns the number of bytes, or -1 when they do not fit in size. */
s32 func_0038E100(u8 *dst, s32 size, u8 *spans, u8 *bits) {
    u8 *start = dst;
    u8 *end = dst + size;
    u32 index = 0;
    u32 left = 0;
    u32 previous = 1;
    u32 run = 0;
    u32 limit = 0x7F;

    for (;;) {
        u8 skip = spans[0];
        u32 bit;

        if (left == 0) {
            left = spans[1];
            index += skip;

            if (index == MASK_BITS) {
                break;
            }

            spans += 2;
            continue;
        }

        bit = (bits[index >> 3] >> (index & 7)) & 1;
        index++;
        left--;

        if (bit == previous) {
            if (run != limit) {
                run++;
            } else {
                *dst = run;
                dst += 2;
                run = 1;
                limit = 0xFF;

                if (dst == end) {
                    return -1;
                }

                dst[-1] = 0;
            }
        } else {
            previous = bit;
            *dst = run;
            dst++;
            limit = 0xFF;

            if (dst == end) {
                return -1;
            }

            run = 1;
        }
    }

    if (run != 0) {
        *dst = run;
        dst++;
    }

    *start = *(s8 *)start * 2 + 1;
    return dst - start;
}
