// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_L39_005ACB68: up to 12 mobys near or far from 1 to 4 cameras, alone or in up to 6 groups. */
static void seed_(uint32_t* a) {
    int k, i, n = rnd(13), g = rnd(7);
    const uint32_t base = 0x01810000u;
    W32(0x24BF5C, base), W32(0x24BF98, g);
    W32(0x241120, 0x01830000u), W32(0x01830000u, 1 + rnd(4));
    for (i = 0; i < 16; i++) {
        WF(0x24B900 + 4 * i, rndf(-50, 50));
    }
    for (k = 0; k < 13; k++) {
        uint32_t m = base + 0x100 * k;
        for (i = 0; i < 0x100; i += 4) {
            W32(m + i, static_cast<uint32_t>(next64()));
        }
        for (i = 0x10; i < 0x20; i += 4) {
            WF(m + i, rndf(-50, 50));
        }
        W8(m + 0x20, k >= n ? 255 : rnd(8) ? rnd(100) : 254);
        W8(m + 0x21, rnd(2) && g ? rnd(g) : 255);
        W8(m + 0x22, rnd(2) ? rnd(3) : rnd(0xF0));
        W32(m + 0x28, rnd(3) ? 0 : static_cast<uint32_t>(next64()));
        W8(m + 0x30, rnd(4) ? rnd(120) : 255), W8(m + 0x31, rnd(5) == 0);
        W16(m + 0x34, (rnd(6) == 0 ? 2 : 0) | (rnd(2) ? 0x1000 : 0));
        W8(m + 0x7E, rnd(4));
    }
    for (k = 0; k < 8; k++) {
        uint32_t list = 0x01840000u + 0x40 * k;
        int len = 1 + rnd(5);
        W32(0x2927E0 + 4 * k, list);
        for (i = 0; i < len; i++) {
            W16(list + 2 * i, rnd(n ? n : 1) | (i == len - 1 ? 0x8000 : 0));
        }
    }
    (void)a;
}

#define SEED(a) seed_(a)
