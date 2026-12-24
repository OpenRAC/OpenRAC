// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Restarting a thread: a dormant one mostly, whose stack is in fresh memory. func_0011ED20 fills a local
   variable, so what it would say is put where each side has that. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t status = mixed_(6) ? 0x10 : one_of_({0, 1, 4, 0x11}), stack = 0x01810000u + 16 * mixed_(4096);
    const uint32_t size = 0x400 + 16 * mixed_(4096);
    for (const uint32_t at : {kStack - 0x70, kStack - 0x30}) {
        W32(at, status), W32(at + 8, stack), W32(at + 12, size);
    }
    (void)a;
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x11F860: return mixed_(8) == 0;
        case 0x124920: return mixed_(8) != 0;
        case 0x11ED20: return mixed_(8) ? mixed_(9) : ~0u - mixed_(9);
        default: return static_cast<uint32_t>(next64());
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
