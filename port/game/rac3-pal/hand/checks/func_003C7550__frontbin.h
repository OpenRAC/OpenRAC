// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_003C7550__frontbin: up to 32 mobys with groups, classes and the flags the routine reads. */
static void seed_(uint32_t* a) {
    uint32_t base = 0x400000u;
    int n = rnd(24), k, j, g = rnd(5);
    a[0] = 0x300000u;
    W32(0x1DA49C, base);
    W32(0x1DA4D8, g);
    for (j = 0; j < 3; j++) {
        WF(0x1D9B00 + 4 * j, (float)rnd(40));
    }
    for (k = 0; k <= n + 8; k++) {
        uint32_t m = base + 0x100 * k;
        W32(m + 40, rnd(2) ? 0 : 0x500000u + 16 * rnd(64));
        W8(m + 32, k == n ? 255 : (rnd(8) ? rnd(100) : 128 + rnd(100)));
        for (j = 0; j < 3; j++) {
            if (rnd(32)) {
                WF(m + 16 + 4 * j, (float)rnd(40));
            } else {
                W32(m + 16 + 4 * j, pick_float());
            }
        }
        W8(m + 48, rnd(4) ? rnd(50) : 255);
        W8(m + 49, rnd(4) == 0);
        W8(m + 33, rnd(2) ? 255 : (g ? rnd(g) : 255));
        W8(m + 34, rnd(6));
        W16(m + 52, (rnd(4) ? 0 : 2) | (rnd(2) ? 0x1000 : 0));
        W8(m + 126, rnd(4));
    }
    for (k = 0; k < 5; k++) {
        uint32_t l = 0x600000u + 64 * k;
        int c = 1 + rnd(4);
        W32(0x2FB3E0 + 4 * k, l);
        for (j = 0; j < c; j++) {
            W16(l + 2 * j, (n + rnd(8)) | (j == c - 1 ? 0x8000 : 0));
        }
    }
}

#define SEED(a) seed_(a)
