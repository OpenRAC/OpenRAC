// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a few points with flags of 0 to 3 in the scratchpad, both side settings of either sign
static void seed_(uint32_t* a) {
    uint32_t n = rnd(12) + 1;
    W32(0x1DA6F0, n);
    W32(0x1DA050, arena() & ~15u);
    W32(0x1DA6F8, rnd(5) - 2);
    W32(0x1DA6FC, rnd(5) - 2);
    for (uint32_t i = 0; i < n + 1; i++) {
        W8(0x70003000 + i, rnd(4));
    }
    a[0] = rnd(4);
}

#define SEED(a) seed_(a)
