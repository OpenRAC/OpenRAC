// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a ribbon of 2 to 8 points near or across the view volume, a viewport, and a clipper returning 0 to 7
static void seed_(uint32_t* a) {
    uint32_t n = 2 + rnd(7);
    W32(0x1DA6F0, n);
    W32(0x1DA050, arena() & ~15u);
    W32(0x1DA6F8, rnd(9) - 4);
    W32(0x1DA6FC, rnd(9) - 4);
    bool inside = rnd(2);
    for (uint32_t i = 0; i < n; i++) {
        W8(0x70003000 + i, rnd(4));
    }
    for (uint32_t i = 0; i < 2 * n + 2; i++) {
        for (int k = 0; k < 3; k++) {
            WF(0x70000000 + i * 16 + k * 4, inside ? rndf(-1, 1) : rndf(-6, 6));
        }
        WF(0x70000000 + i * 16 + 12, rndf(1, 5));
    }
    for (int k = 0; k < 4; k++) {
        WF(0x225900 + 0x190 + k * 4, rndf(-300, 300));
        WF(0x225900 + 0x1A0 + k * 4, rndf(1000, 3000));
        WF(0x1DA6E0 + k * 4, rndf(-500, 500));
    }
    a[0] = 1 + rnd(2);
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) rnd(8)
