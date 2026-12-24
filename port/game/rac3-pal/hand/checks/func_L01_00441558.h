// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a few joints in the scratchpad, each naming a parent matrix of plain floats
static void seed_(uint32_t* a) {
    uint32_t n = rnd(5) + 1, root = arena();
    a[0] = n;
    a[1] = root;
    for (int i = 0; i < 16; i++) {
        WF(root + 4 * i, rndf(-10, 10));
    }
    for (uint32_t j = 0; j < n + 2; j++) {
        for (int i = 0; i < 16; i++) {
            WF(0x70000000 + 64 * j + 4 * i, rndf(-2, 2));
        }
        uint32_t p = arena();
        for (int i = 0; i < 16; i++) {
            WF(p + 4 * i, rndf(-10, 10));
        }
        W32(0x70000000 + 64 * j + 108, p);
    }
}

#define SEED(a) seed_(a)
