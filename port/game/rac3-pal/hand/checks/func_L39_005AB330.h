// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
static void seed_(uint32_t* a) {
    const uint32_t f18 = 0x01810000u, f14 = 0x01811000u, q = 0x01812000u, rec = 0x01813000u, table = 0x01814000u;
    const uint32_t n3 = rnd(9), n0 = 8 + rnd(9);
    a[1] = rnd(4), a[2] = rnd(4), a[3] = 0x01815000u;
    W32(a[0] + 0x18, f18), W32(a[0] + 0x14, f14);
    W8(f18 + 8, n3), W8(f14 + 8, n0), W32(f18 + 0x1C, table), W32(f18 + 4 * a[1] + 0x48, q);
    W32(q + 4 * a[2] + 28, rec);
    W16(rec + 6, rnd(3) ? rnd(20) : n3 / 2), W16(rec + 10, rnd(20)), W16(rec + 14, rnd(20));
    for (uint32_t i = 0; i < 16; i++) W8(table + 4 + i, rnd(16));
    const uint32_t end = a[3] + ((int16_t)((n0 + (R32(rec + 8) >> 16) + (R32(rec + 12) >> 16) + 1) >> 1)) * 16;
    if (rnd(2)) W32(end, 0), W32(end + 4, 0);
}
#define SEED(a) seed_(a)
