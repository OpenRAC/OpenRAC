// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* short copies, a third overlapping, both aligned or not */
static void seed_(uint32_t* a) {
    uint32_t base = kArena + 0x1000 + rnd(64) * 16;
    a[1] = base + 512 + (rnd(2) ? 0 : rnd(16));
    a[0] = rnd(3) == 0 ? a[1] + rnd(40) : base + 2048 + (rnd(2) ? 0 : rnd(16));
    a[2] = rnd(120);
    for (uint32_t i = 0; i < 256; i++) {
        W8(a[1] + i, rnd(256));
    }
}

#define SEED(a) seed_(a)
