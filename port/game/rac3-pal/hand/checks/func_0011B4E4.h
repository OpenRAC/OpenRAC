// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// two strings, the first at every alignment and of many lengths
static void seed_(uint32_t* a) {
    uint32_t d = arena(16) + (rnd(2) ? 0 : rnd(2) ? 8 : rnd(16));
    uint32_t n = rnd(80);
    for (uint32_t i = 0; i < n; i++) {
        W8(d + i, rnd(4) == 0 ? 0x80 + rnd(128) : 1 + rnd(255));
    }
    W8(d + n, 0);
    a[0] = d;
}

#define SEED(a) seed_(a)
