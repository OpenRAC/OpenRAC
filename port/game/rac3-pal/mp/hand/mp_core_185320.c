/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The voice encoder's two sums in the multiplayer program (hand-written assembly), in C. */
#include "common.h"

/* What a sum starts from, so that none is 0. */
#define TINY 1e-16f

extern f32* D_002409A0; /* the window's 256 weights */

/* How well a pitch period fits the spectrum. The harmonics of the period are taken a band of 0x8000
 * at a time: in each, the peak with the most energy by the window stands for the harmonic, and is
 * compared with the energy of the bin the harmonic falls into. indices: the peaks' bins, in order. */
f32 func_00185320(f32 period, s32* indices, s32 peakCount, f32* energy, s32 count, f32 scale) {
    s32 step = 0x10000000 / (s32)(period * 128.0f);
    s32 width = (s32)(period * 64.0f);
    s32 at = step;
    s32 limit = 0x4000;
    s32 index = *indices;
    s32 bin = (at + 0x800) >> 12;
    f32 matched = 0.0f;
    f32 power = TINY;

    while (index * width < limit) {
        index = *++indices;
    }
    if (bin < count) {
        matched = TINY;
    }
    while (bin < count) {
        f32 best = TINY;

        for (limit += 0x8000; index * width < limit; index = *++indices) {
            f32 weighted = energy[index] * D_002409A0[(u32)(index * width) >> 7 & 0xFF];

            if (best < weighted) {
                best = weighted;
            }
        }
        matched += best * energy[bin];
        power += energy[bin] * energy[bin];
        at += step;
        bin = (at + 0x800) >> 12;
    }
    return scale * (matched * 0.5f - power * 0.375f);
}

/* The sum of a[i] * b[i] over count pairs, at least three. */
f32 func_00185480(const f32* a, const f32* b, s32 count) {
    f32 sum = a[0] * b[0];
    s32 i = 1;

    do {
        sum += a[i] * b[i];
        i++;
    } while (i < count - 1);
    return sum + a[i] * b[i];
}
