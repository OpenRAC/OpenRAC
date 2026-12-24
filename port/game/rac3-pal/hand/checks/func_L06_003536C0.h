// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A walk along a line of points, open or closed, from one of them; the test of each stretch finds a place on it or not. */
#include "called.h"
static uint32_t near_;
static void seed_(uint32_t* a) {
    const uint32_t c = 0x01840000u, y = 0x01841000u, line = 0x01842000u, n = 2 + rnd(6);
    near_ = 2 + rnd(12);
    a[0] = c, a[1] = 0x01843000u, a[2] = 0x01843100u;
    W32(y + 0x358, line), W32(y + 0x340, rnd(2)), W32(line, n);
    for (uint32_t i = 4; i < 0x100; i += 4) {
        WF(line + i, rndf(-20, 20));
    }
    for (uint32_t i = 0; i < 0x40; i += 4) {
        WF(0x01844000u + i, rndf(-20, 20));
    }
    W32(c, y), W32(c + 4, rnd(n)), W32(c + 8, 0x01844000u), W32(c + 12, 0x01844010u);
    W32(c + 16, 0x01844020u), WF(c + 20, rndf(0, 3)), WF(c + 24, rnd(2) ? 0.0f : rndf(0, 3));
}
static void called_(uint32_t at, const std::vector<uint32_t>& args) {
    if (at == 0x003532B8u) {
        vector_out_(args[5], 0x01842010u + 16 * (args[2] & 7), args[2]);
    }
    if (at == 0x004297E0u) {
        vector_out_(args[0], args[4], 1), vector_out_(args[1], args[5], 2);
        // By the stretch's first number: the same on both sides.
        uint32_t w;
        memcpy(&w, now_(args[4]), 4);
        w = w * 0x9E3779B1u >> 8;
        now32_(args[2], fbits(w % near_ == 0 ? 0.25f : -0.5f)), now32_(args[3], fbits((w >> 8) % near_ == 0 ? 0.75f : 1.5f));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rnd(9) ? 0.0f : 50.0f) : mixed_(3) != 0)
