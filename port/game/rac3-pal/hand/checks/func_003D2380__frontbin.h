// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// 1 to 8 points' worth of ribbon with facings of 0 to 3 and both side words of either sign
static void seed_(uint32_t* a) {
    uint32_t n = 1 + rnd(8);
    W32(0x1DA6F0, n);
    W32(0x1DA050, arena() & ~15u);
    W32(0x1DA6F8, rnd(9) - 4);
    W32(0x1DA6FC, rnd(9) - 4);
    for (uint32_t i = 0; i < n; i++) {
        W8(0x70003000 + i, rnd(4));
    }
    a[0] = 1 + rnd(2);
}

#define SEED(a) seed_(a)
