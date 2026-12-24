// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Two skill points for being quick, on Aquatos (4) and Tyhrranosis (12): a time played since the level's start
   above and below the limit, and each of the things that forbid it. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t event = 0x01810000u, level = mixed_(12) ? one_of_({4, 12}) : mixed_(14), start = mixed_(9999);
    W32(0x1D545C, level), W32(event, mixed_(8) ? 100 : 99), W8(0x142738, mixed_(8) == 0), W8(0x1439F4, mixed_(8) == 0);
    W32(0x1A7DD0, start), W32(0x1D4C38, start + (mixed_(2) ? 216000 : 72000) + (mixed_(2) ? mixed_(3) : mixed_(200000)));
    W32(0x1A8414, mixed_(6) ? 0 : ~0u), W32(0x1A842C, mixed_(6) ? 0 : ~0u);
    for (uint32_t i = 0; i < 16; i++) {
        W32(0x1C5290 + 64 * level + 4 * i, mixed_(8) ? 3 : mixed_(4));
    }
    a[1] = event;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (at == 0x3273E8 ? mixed_(16) : mixed_(6) == 0)
