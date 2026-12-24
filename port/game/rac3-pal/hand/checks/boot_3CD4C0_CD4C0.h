// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* the particle pool's globals: pool, search start, highest used, count; bitmaps; particles; the update table */
static uint32_t pool_seed() {
    uint32_t base = 0x00300000 + rnd(16) * 0x40;
    W32(0x1DA5C0, base);
    W32(0x1DA5C4, rnd(8) == 0 ? 0x7F0 + rnd(32) : rnd(128));
    W32(0x1DA5C8, rnd(8) == 0 ? (uint32_t)-1 : rnd(8) == 1 ? 0x7F0 + rnd(16) : rnd(128));
    W32(0x1DA5CC, rnd(100));
    for (int i = 0; i < 0x200; i++) {
        W8(0x2FC640 + i, rnd(3) == 0 ? rnd(256) : rnd(2) ? 0xFF : 0);
    }
    int k = rnd(16);
    for (int i = 0; i < 0x200; i++) {
        if (k == 0) {
            W8(0x2FC640 + i, 0xFF);
        } else if (k == 1) {
            W8(0x2FC640 + i, 0);
        }
    }
    for (int i = 0; i < 0x100; i++) {
        W8(base + i * 0x40, rnd(4));
        W8(base + i * 0x40 + 1, rnd(3) == 0 ? 0x80 | rnd(128) : rnd(128));
    }
    for (int i = 0; i < 4; i++) {
        W32(0x2FCC40 + 4 * i, 0x3B0000 + 16 * i);
    }
    return base;
}

static void s4c0(uint32_t* a) {
    pool_seed();
    (void)a;
}

#define SEED(a) s4c0(a)
