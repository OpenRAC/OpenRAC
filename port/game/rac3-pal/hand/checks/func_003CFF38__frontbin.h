// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a few textures with sides and flags of every kind; now and then video memory nearly full */
static void seed_(uint32_t* a) {
    int n = rnd(10);
    W32(0x1DA668, n);
    W32(0x1DA050, 0x00300000 + rnd(16) * 16);
    for (int i = 0; i < 16; i++) {
        W8(0x70003C00 + i, rnd(4));
        W32(0x2FD200 + 4 * i, ((4 + rnd(6)) << 28) | (rnd(0x100000) << 4));
    }
    a[0] = (rnd(3) == 0 ? 0x3F00 + rnd(0x100) : rnd(0x3000)) << 8;
}

#define SEED(a) seed_(a)
