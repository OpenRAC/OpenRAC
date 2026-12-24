// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a few uploads with and without pixels and palettes, the packet in free memory
static void seed_(uint32_t*) {
    uint32_t n = rnd(5);
    W32(0x1D9BFC, n);
    W32(0x1DA050, arena() + (rnd(4) ? 0 : 4 * rnd(4)));
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = 0x225C00 + i * 16;
        W32(at, rnd(4) ? 0x100000 + rnd(4096) * 16 : 0);
        W16(at + 4, rnd(12));
        W16(at + 6, rnd(65536));
        W32(at + 8, rnd(4) ? 0x200000 + rnd(4096) * 16 : 0);
        W16(at + 12, rnd(5) ? (rnd(11) | (rnd(11) << 8)) : 0);
        W16(at + 14, rnd(65536));
    }
}

#define SEED(a) seed_(a)
