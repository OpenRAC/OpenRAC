// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A frame of a scene (0x1E6D80): before it starts, near its end, skipped with a button, over, and running
   with a few mobys, some of the classes it treats apart. The calls that scale a vector do so. */
#include "called.h"

static void seed_(uint32_t* a) {
    const uint32_t scene = 0x1E6D80, pad = 0x01810000u, frame = mixed_(3) ? mixed_(200) : 14 + mixed_(20);
    const uint32_t length = mixed_(12) ? frame + (mixed_(6) ? mixed_(40) : 0) : 0, mobys = mixed_(5);
    W8(scene + 0x60, mixed_(20) == 0), W16(scene + 0x40, length), W32(scene + 0x34, frame), W32(scene + 0x38, mixed_(2) ? mixed_(20) : mixed_(120));
    W32(scene + 0x3C, mixed_(3)), W16(scene + 0x44, mobys), W16(scene + 0x48, mixed_(2) ? mixed_(200) : 0x7000);
    WF(0x1DF950, mixed_(3) ? 0.0f : rndf(0, 2)), W32(0x1D4D40, mixed_(3) ? one_of_({0, 0x40}) : one_of_({1, 2, 0x80, 0x42, 0xC1}));
    W32(0x1D52FC, pad), W32(pad + 0x1A4, mixed_(2) ? 0 : one_of_({1, 0x800, 0x900, 0x600})), W32(0x143950, mixed_(2)), W16(0x1CCFD4, mixed_(2));
    for (uint32_t i = 0; i < mobys; i++) {
        const uint32_t m = 0x01820000u + 0x100 * i;
        W32(scene + 0x1A0 + 4 * i, m), W32(m + 0x68, 0x01821000u + 0x1000 * i), W16(m + 0xB4, mixed_(2)), W8(m + 0x63, mixed_(3) != 0), W8(m + 0x6F, mixed_(2));
        W16(m + 0xAA, one_of_({0, 3947, 10, 6601, 4441, 8043, 87, 601, 5, 6}));
        for (uint32_t k = 0; k < 4; k++) {
            WF(m + 4 * k, rndf(-50, 50)), WF(m + 0xF0 + 4 * k, rndf(-50, 50));
        }
        for (uint32_t k = 0; k < 0x400; k++) {
            WF(0x01821000u + 0x1000 * i + 4 * k, rndf(-50, 50));
        }
    }
    (void)a;
}

static void called_(uint32_t at, const std::vector<uint32_t>& a) {
    if (at == 0x40E3C0) {
        vector_out_(a[0], a[1], a[2]);
    }
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (kind == 'f' ? fbits(rndf(0, 40)) : mixed_(2))
