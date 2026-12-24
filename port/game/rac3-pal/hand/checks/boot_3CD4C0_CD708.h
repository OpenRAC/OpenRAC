// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#include "pool.h"

static void s708() {
    uint32_t base = pool_seed();
    W32(0x1DA5C8, rnd(8) == 0 ? (uint32_t)-1 : rnd(12));
    W32(0x1DA5C4, rnd(100));
}

#define SEED(a) s708()
// The disc keeps its return address in D_001DA5D8 while it calls out; the C stores 0, and nothing reads it.
#define AFTER_DISC(ram, vf) memset((ram) + 0x001DA5D8u, 0, 4)
