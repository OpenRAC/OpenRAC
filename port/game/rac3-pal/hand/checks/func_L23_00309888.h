// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The marker there, or missing until the call that makes it. */
#include "called.h"
static bool made_;
static void seed_(uint32_t* a) {
    const uint32_t o = 0x01840000u;
    made_ = rnd(5);
    a[0] = 0x01841000u, a[1] = 0x01842000u, a[2] = rnd(100);
    W32(0x001DC5F4u, rnd(3) ? o : 0), W32(o + 0x68, o + 0x200), W16(o + 0xAA, rnd(4) ? 0x5F3 : rnd(9));
}
static void called_(uint32_t at, const std::vector<uint32_t>&) {
    if (at == 0x00309798u && made_) {
        now32_(0x001DC5F4u, 0x01840000u);
    }
}
#define SEED(a) seed_(a)
