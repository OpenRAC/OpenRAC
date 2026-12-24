// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "pool.h"

/* A record of the pool, often the highest used one, sometimes with no used record below it. */
static void seed_(uint32_t* a) {
    uint32_t base = pool_seed(), index = rnd(128);
    W32(0x1DA5C8, rnd(3) ? index : rnd(128));
    if (rnd(4) == 0) {
        for (uint32_t i = 0; i < 16; i++) {
            W8(0x2FC640 + i, 0);
        }
    }
    a[0] = base + index * 0x40;
}

#define SEED(a) seed_(a)
