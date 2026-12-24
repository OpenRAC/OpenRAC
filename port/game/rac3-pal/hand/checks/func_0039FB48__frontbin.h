// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A picture of half bytes, the table of what each adds, and room for the bits made of it. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t picture = 0x01810000u;
    W32(0x0022CF8C, picture);
    for (uint32_t i = 0; i < 512 * 64; i += 4) {
        W32(picture + i, mixed_(0x10000) | mixed_(0x10000) << 16);
    }
    for (uint32_t i = 0; i < 16; i++) {
        W32(0x001D6CF8 + 4 * i, mixed_(9) - 4);
    }
    a[0] = 0x01840000u;
}
#define SEED(a) seed_(a)
#define LONGEST 3'000'000
