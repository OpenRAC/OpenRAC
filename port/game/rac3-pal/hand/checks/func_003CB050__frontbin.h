// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_003CB050__frontbin: up to 5 entries naming up to 11 textures, and an address near or far from the limit. */
static void seed_(uint32_t* a) {
    int n = rnd(6), m = rnd(12), k, j;
    W32(0x1DA480, n);
    W32(0x1DA48C, m);
    W32(0x1DA050, 0x00300000u + (rnd(0x10000) & 0xFFF0u));
    for (k = 0; k < 8; k++) {
        W32(0x70003A00u + 4 * k, rnd(6) ? rnd(200) : 0x40000000u);
        W32(0x2DDC30 + 4 * k, rnd(200));
        for (j = 0; j < 16; j++) {
            W8(0x2DE3B0 + 16 * k + j, rnd(5) && j < 15 ? rnd(12) : 255);
        }
    }
    for (k = 0; k < 16; k++) {
        W32(0x2DD430 + 4 * k, (rnd(12) << 28) | (next64() & 0x0FFFFFFF));
    }
    a[0] = rnd(4) ? rnd(0x200000) : 0x3FF000u - rnd(0x4000);
}

#define SEED(a) seed_(a)
