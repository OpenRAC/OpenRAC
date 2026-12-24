// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// the particle pool: pointer, search start, highest used, count and a bitmap with full runs
static void seed_(uint32_t*) {
    W32(0x1E0278, 0x00300000 + rnd(16) * 0x40);
    W32(0x1E027C, rnd(8) == 0 ? 0x7F0 + rnd(32) : rnd(128));
    W32(0x1E0280, rnd(8) == 0 ? 0x7F0 + rnd(16) : rnd(128));
    W32(0x1E0284, rnd(100));
    int k = rnd(8);
    for (int i = 0; i < 0x200; i++) {
        W8(0x220840 + i, k == 0 ? 0xFF : rnd(3) == 0 ? rnd(256) : rnd(2) ? 0xFF : 0);
    }
}

#define SEED(a) seed_(a)
