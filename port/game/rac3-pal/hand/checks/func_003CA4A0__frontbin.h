// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// an object whose model holds joint chains, and a list of them
static void seed_(uint32_t* a) {
    uint32_t object = 0x00400000, model = 0x00400100, table = 0x00400200, list = 0x00400400,
             out = 0x00401000;
    W32(object + 36, model);
    W32(model + 28, table);
    for (int c = 0; c < 8; c++) {
        uint32_t chain = 0x00400800 + 32 * c, n = 1 + rnd(8);
        W32(table + 4 + 4 * c, chain);
        W16(chain, n);
        for (uint32_t i = 0; i < n; i++) {
            W8(chain + 4 + i, rnd(120));
        }
    }
    uint32_t count = 1 + rnd(8);
    for (uint32_t i = 0; i < count; i++) {
        W32(list + 4 * i, rnd(8));
    }
    a[0] = object;
    a[1] = count;
    a[2] = list;
    a[3] = out;
}

#define SEED(a) seed_(a)
