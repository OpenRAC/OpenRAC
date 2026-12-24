// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A message's colour and size, which change around five times a second apart: the count at and next to
   each of them. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    static const uint32_t from[] = {0, 50, 58, 110, 118, 170, 178, 230, 238, 290, 298};
    W32(0x1A4BE0 + 560, from[mixed_(11)] + mixed_(8)), WF(0x1D8060, rndf(0, 3));
    for (uint32_t i = 0; i < 3; i++) {
        W32(0x1D8068 + 4 * i, mixed_(256));
    }
    (void)a;
}
#define SEED(a) seed_(a)
