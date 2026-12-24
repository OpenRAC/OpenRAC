// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a run of used blocks to free
static void seed_(uint32_t* a) {
    uint32_t block = rnd(512), n = rnd(16);
    for (uint32_t i = 0; i < 80; i += 4) {
        W32(0x2FB320 + i, 0xFFFFFFFFu);
    }
    a[0] = block;
    a[1] = n;
}

#define SEED(a) seed_(a)
