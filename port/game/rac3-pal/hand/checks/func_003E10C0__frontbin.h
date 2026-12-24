// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a few entries with near spheres and partly filled slot lists; an output list that can fill up */
static void seed_(uint32_t* a) {
    static const uint16_t ids[] = {0xFFFF, 0xFFF3, 0xFF21, 0xF321, 0x4321, 0x0000};
    uint32_t table = 0x00300000 + rnd(16) * 64;
    int n = rnd(12);
    W32(0x1DA748, table);
    W32(0x1DA74C, table + 32 * n);
    for (int i = 0; i < 16; i++) {
        for (int k = 0; k < 3; k++) {
            WF(table + i * 32 + 4 * k, rndf(-3, 3));
        }
        WF(table + i * 32 + 12, rndf(0, 3));
        W16(table + i * 32 + 30, ids[rnd(6)]);
    }
    a[3] = 0x00310000;
    for (int k = 0; k < 3; k++) {
        WF(a[3] + 4 * k, rndf(-3, 3));
    }
    WF(a[3] + 12, rndf(0, 3));
    a[0] = 0x00320000;
    a[1] = a[0] + 2 * (1 + rnd(8));
    a[2] = rnd(15);
}

#define SEED(a) seed_(a)
