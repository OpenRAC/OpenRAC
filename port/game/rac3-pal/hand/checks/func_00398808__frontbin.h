// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A block of up to four pictures, each its size and its data, for one of the first sixteen groups. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t block = 0x01810000u, count = mixed_(5);
    W32(0x001D4B60 + 4, block), W32(block, count);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t at = 0x100 + 0x800 * i;
        W32(block + 4 + 4 * i, at), W32(block + at + 8, 16u << mixed_(6)), W32(block + at + 0xC, 16u << mixed_(6));
    }
    a[0] = mixed_(16);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (at == 0x00381CB0 ? mixed_(3) * mixed_(16) : mixed_(300))
