// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a matrix, a viewport and 1 to 8 segments of points, some matrices leaving every point inside the view
static void seed_(uint32_t* a) {
    uint32_t n = 1 + rnd(8);
    uint32_t p = a[0] & ~15u;
    bool inside = rnd(2);
    a[1] = n;
    for (int c = 0; c < 4; c++) {
        for (int k = 0; k < 4; k++) {
            float v = rndf(-1, 1);
            if (inside) {
                v = c == 3 ? (k == 3 ? 20000.0f : rndf(-10, 10)) : rndf(-0.001f, 0.001f);
            }
            WF(0x2222C0 + 0xC0 + c * 16 + k * 4, v);
        }
    }
    for (int k = 0; k < 4; k++) {
        WF(0x222400 + k * 4, rndf(-2, 2));
        WF(0x225900 + 0x190 + k * 4, rndf(-300, 300));
        WF(0x225900 + 0x1A0 + k * 4, rndf(1000, 3000));
        WF(0x1DA6E0 + k * 4, rndf(-500, 500));
    }
    for (uint32_t i = 0; i < 2 * n + 2; i++) {
        for (int k = 0; k < 4; k++) {
            WF(p + i * 16 + k * 4, rndf(-4, 4));
        }
    }
}

#define SEED(a) seed_(a)
