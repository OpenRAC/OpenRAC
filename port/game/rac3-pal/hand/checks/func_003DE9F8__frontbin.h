// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a list of entry indices into a table of slot lists that do and do not hold the slot */
static void seed_(uint32_t* a) {
    uint32_t table = 0x00300000 + rnd(16) * 64;
    W32(0x1DA704, table);
    a[2] = rnd(15);
    for (int i = 0; i < 16; i++) {
        uint32_t v = 0;
        for (int k = 0; k < 4; k++) {
            v |= (rnd(3) == 0 ? a[2] : rnd(3) == 0 ? 15 : rnd(16)) << (4 * k);
        }
        if (rnd(8) == 0) {
            v = 0xFFF0 | a[2];
        }
        if (rnd(8) == 0) {
            v = 0xF0FF | a[2] << 8;
        }
        W16(table + i * 32 + 26, v);
    }
    a[0] = 0x00320000;
    int n = rnd(12);
    for (int i = 0; i < n; i++) {
        W16(a[0] + 2 * i, rnd(16));
    }
    a[1] = a[0] + 2 * n;
}

#define SEED(a) seed_(a)
