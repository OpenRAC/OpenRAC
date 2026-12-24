// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A row of the table with parts of 0 or more sectors (one in four has none, or less). */
static void seed_(uint32_t* a) {
    const uint32_t row = rnd(4), first = rnd(10000);
    a[0] = rnd(16);
    W32(0x25CEF0, row), W32(0x25CF2C, arena());
    W32(0x1F8A00 + 0x1258 + 332 * row + 4 * a[0], first);
    W32(0x1F8A00 + 0x1258 + 332 * row + 4 * a[0] + 4, first + (rnd(4) ? 1 + rnd(500) : 0u - rnd(3)));
}
#define SEED(a) seed_(a)
