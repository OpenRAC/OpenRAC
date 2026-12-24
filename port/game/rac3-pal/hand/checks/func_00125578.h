// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_00125578: a chain of up to 4 timed entries, due or not, with and without a timer overflow. */
static void seed_() {
    int k;
    W32(0x10001000, rnd(0x10000));
    W32(0x10001010, (rnd(8) ? 0x400 : 0) | (rnd(2) ? 0x800 : 0) | rnd(4));
    W32(0x13F288, rnd(4)), W32(0x13F28C, 0);
    W32(0x13F298, rnd(100)), W32(0x13F29C, rnd(0x100000));
    W32(0x13F2A0, rnd(8) ? 0x01810000u : 0);
    for (k = 0; k < 4; k++) {
        uint32_t e = 0x01810000u + 64 * k;
        W32(e + 8, rnd(16)), W32(e + 12, static_cast<uint32_t>(next64()));
        W32(e + 16, rnd(1000)), W32(e + 20, 0);
        W32(e + 24, rnd(1000)), W32(e + 28, 0);
        W32(e + 32, rnd(4) ? rnd(100000) + 1000 : 0x7FFFFFFFu), W32(e + 36, rnd(8) ? 0 : 0x100);
        W32(e + 40, 0x00300000u), W32(e + 48, rnd(1000));
    }
}

#define SEED(a) seed_()
#define RETURNS(at, n, kind)                                                                       \
    ((at) == 0x125540u ? (rnd(3) ? 0x01810000u + 64 * rnd(4) : 0)                                  \
     : rnd(4) == 0     ? 0u                                                                        \
     : rnd(3) == 0     ? 0xFFFFFFFFu                                                               \
     : rnd(2)          ? rnd(0x8000)                                                               \
                       : static_cast<uint32_t>(next64()))
