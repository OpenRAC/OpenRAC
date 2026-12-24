// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_00191A78: a key map in the order of its keys, and a key it may have. */
static void seed_(uint32_t* a) {
    const uint32_t map = 0x01810000u, count = rnd(60);
    uint32_t key = 0;
    for (uint32_t i = 0; i < count; ++i) {
        key += 1 + rnd(4);
        W16(map + 10 * i, key << 8 | rnd(256));
        for (uint32_t k = 1; k < 5; ++k) {
            W16(map + 10 * i + 2 * k, rnd(0x10000));
        }
    }
    a[0] = rnd(key + 3);
    a[1] = rnd(16);
    a[2] = map;
    a[3] = count;
}

#define SEED(a) seed_(a)
