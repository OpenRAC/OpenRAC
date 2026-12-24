// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "pool.h"

static void s608(uint32_t* a) {
    uint32_t base = pool_seed(), hi = R32(0x1DA5C8), s;
    s = (hi < 0x800 && rnd(2)) ? hi : rnd(0x100);
    if (rnd(8) == 0) {
        s = 0;
    }
    a[0] = base + s * 0x40;
    if (s == hi && rnd(4) == 0) {
        for (uint32_t i = 0; i < 0x100; i++) {
            W8(0x2FC640 + i, 0);
        }
    }
}

#define SEED(a) s608(a)
