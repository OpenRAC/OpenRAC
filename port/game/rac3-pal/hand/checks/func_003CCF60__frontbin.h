// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A table of up to six keys ended by -1, each with a word and a record of the array it is counted in, and a list with
   room left in it. */
static void seed_(uint32_t* a) {
    const uint32_t n = rnd(7);
    for (uint32_t i = 0; i <= n; i++) {
        W32(0x00380F00 + 12 * i, i == n ? 0xFFFFFFFFu : 3 * i + 1);
        W32(0x00380F00 + 12 * i + 4, static_cast<uint32_t>(next64()));
        W32(0x00380F00 + 12 * i + 8, 0x00380F0C + 36 * rnd(200));
    }
    W32(0x001DA480, rnd(0x40)), W32(0x001DA484, rnd(0x40));
    a[0] = 3 * rnd(n + 2) + 1, a[1] = rnd(2);
}
#define SEED(a) seed_(a)
