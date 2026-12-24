// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Freeing a thread's RPC contexts: a list of up to five, for one thread, for all of them (-1) or for the
   calling one (0). func_L39_005197A8 takes the context off the list, which ends the loop over all. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t first = 0x01810000u, n = mixed_(6);
    for (uint32_t i = 0; i < n; i++) {
        W32(first + 0x80 * i, i + 1 < n ? first + 0x80 * (i + 1) : 0), W32(first + 0x80 * i + 8, 0x100 + mixed_(5));
    }
    W32(0x46F548, n ? first : 0), W32(0x46F544, mixed_(2) ? 0 : mixed_(4) - 1u), W32(0x46F540, mixed_(99));
    a[0] = mixed_(3) == 0 ? ~0u : mixed_(3) ? 0x100 + mixed_(5) : 0;
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x126150: return 0x100 + mixed_(5);
        case 0x519058: return mixed_(8) ? mixed_(3) : ~0u - mixed_(3);
        case 0x5197A8:
            if (const uint32_t head = read_now_(0x46F548)) {
                now32_(0x46F548, read_now_(head));
            }
            return 0;
        default: return mixed_(3);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
