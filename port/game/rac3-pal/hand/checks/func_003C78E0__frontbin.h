// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a partly full bitmap with a free word at the end, sizes 1 to 8
static void seed_(uint32_t* a) {
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t w = rnd(3) ? 0xFFFFFFFFu : (rnd(0x10000) | (rnd(0x10000) << 16));
        if (rnd(3) == 0) {
            w |= rnd(0x10000) | (rnd(0x10000) << 16);
        }
        W32(0x2FB320 + i * 4, w);
    }
    W32(0x2FB320 + 16 * 4, 0);
    a[0] = 1 + rnd(8);
}

#define SEED(a) seed_(a)
