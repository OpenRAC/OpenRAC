// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Spans (skip, count) that add up to the mask's 0x40000 bits, a bitmap with long runs, and room that may be too small. */
static void seed_(uint32_t* a) {
    uint32_t left = 0x40000, at = 0x00500000;
    uint32_t dense = rnd(3);
    while (left) {
        uint32_t skip = rnd(256), count = dense == 0 ? 255 : rnd(256);
        skip = skip > left ? left : skip;
        count = count > left - skip ? left - skip : count;
        W8(at, skip);
        W8(at + 1, count);
        at += 2;
        left -= skip + count;
    }
    W16(at, 0);
    for (uint32_t i = 0, value = 0; i < 0x8000; i++) {
        value = rnd(dense == 2 ? 4 : 40) ? value : (rnd(3) ? (rnd(2) ? 255 : 0) : rnd(256));
        W8(0x00600000 + i, value);
    }
    a[0] = 0x00400000;
    a[1] = rnd(4) ? 0x20000 : 2 * rnd(200) + rnd(2);
    a[2] = 0x00500000;
    a[3] = 0x00600000;
}

#define SEED(a) seed_(a)
