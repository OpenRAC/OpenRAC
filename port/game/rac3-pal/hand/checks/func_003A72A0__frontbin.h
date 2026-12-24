// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The end of a scene: the sounds are quiet after a few frames, the disc after a few looks, and up to five of the
   scene's mobys are left. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t mobys = 0x01810000u, classes = 0x01820000u;
    W16(0x001CCFD0 + 0x76, rnd(10)), W16(0x001CCFD0 + 0x9E, rnd(10));
    W32(0x001CCFD0 + 0x6C, mixed_(2)), W32(0x001CCFD0 + 0x24, mixed_(2) ? 0xFFFFFFFFu : 3), W32(0x001CCFD0 + 0x94, mixed_(2));
    W16(0x00225700 + 0x44, rnd(6));
    for (uint32_t i = 0; i < 6; i++) {
        W32(0x00225700 + 0x1A0 + 4 * i, mixed_(3) ? mobys + 0x100 * i : 0);
        W32(mobys + 0x100 * i + 0x24, classes + 0x100 * i), W8(classes + 0x100 * i + 0xC, 1 + mixed_(8));
    }
    W32(0x001A4BE0 + 0x12A0, mixed_(2) ? mobys + 0x800 : 0), W32(0x001D9DD8, mixed_(2) ? mobys + 0x900 : 0);
    (void)a;
}
static uint32_t returns_(uint32_t at, size_t n) {
    if (at == 0x003A4288 && n > 4) {
        now32_(0x001CCFD0 + 0x6C, 0), now32_(0x001CCFD0 + 0x24, 0xFFFFFFFFu), now32_(0x001CCFD0 + 0x94, 0);
    }
    return at == 0x0013B620 ? n < 12 : 0;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at, n)
