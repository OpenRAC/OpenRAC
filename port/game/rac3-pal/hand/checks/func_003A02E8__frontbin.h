// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a few texture entries, each with or without its two halves, and a packet cursor
static void s3A02E8() {
    uint32_t n = rnd(5);
    W32(0x1D9BFC, n);
    W32(0x1DA050, arena());
    for (uint32_t i = 0; i < 0x50; i += 4) {
        W32(0x1D75D0 + i, static_cast<uint32_t>(next64()));
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t e = 0x225C00 + 16 * i;
        W32(e, rnd(3) == 0 ? 0 : static_cast<uint32_t>(next64()));
        W16(e + 4, static_cast<uint32_t>(next64()));
        W16(e + 6, static_cast<uint32_t>(next64()));
        W32(e + 8, rnd(3) == 0 ? 0 : static_cast<uint32_t>(next64()));
        uint32_t shape = rnd(8) == 0 ? 0 : rnd(10) | (rnd(10) << 8);
        if (rnd(8) == 0) {
            shape = static_cast<uint32_t>(next64());
        }
        W16(e + 12, shape);
        W16(e + 14, static_cast<uint32_t>(next64()));
    }
}

#define SEED(a) s3A02E8()
