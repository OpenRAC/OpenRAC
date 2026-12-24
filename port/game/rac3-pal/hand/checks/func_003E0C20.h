// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* objects near and far with short texture lists; video memory now and then nearly full */
static void seed_(uint32_t* a) {
    int textures = 1 + rnd(16);
    int count = rnd(10);
    W32(0x1DA744, count);
    W32(0x1DA75C, textures);
    W32(0x1DA050, 0x00320000 + rnd(16) * 16);
    for (int i = 0; i < 16; i++) {
        W32(0x70003100 + 4 * i, rnd(5) == 0 ? 0x7FFFFFFF : rnd(3000));
        W32(0x3062C0 + 4 * i, rnd(3000));
        int n = rnd(6);
        for (int k = 0; k < 16; k++) {
            W8(0x3068C0 + 16 * i + k, k < n ? rnd(textures) : 0xFF);
        }
        W32(0x305AC0 + 4 * i, ((6 + rnd(4)) << 28) | (rnd(0x100000) << 4));
    }
    a[0] = (rnd(3) == 0 ? 0x3F00 + rnd(0x100) : rnd(0x3000)) << 8;
}

#define SEED(a) seed_(a)
