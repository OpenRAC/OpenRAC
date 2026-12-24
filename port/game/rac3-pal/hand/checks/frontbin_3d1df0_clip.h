// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a short list of segments in the scratchpad; some with equal ends (zero divisor), some with tiny values */
static void seg(uint32_t* a) {
    W32(0x1DA6F0u, 1 + rnd(4));
    for (uint32_t i = 0; i < 4; i++) {
        if (!rnd(6)) {
            uint32_t p = 0x70000000u + i * 32;
            for (int k = 0; k < 4; k++) {
                W32(p + 16 + k * 4, *(uint32_t*)mem(p + k * 4));
            }
        }
        if (!rnd(8)) {
            uint32_t p = 0x70000000u + i * 32 + 4 * rnd(8);
            W32(p, rnd(2) ? 0x00400000u : 0x80000001u);
        }
        if (!rnd(8)) {
            uint32_t p = 0x70000000u + i * 32 + 4 * rnd(8);
            WF(p, 0.0f);
        }
    }
}

#define SEED(a) seg(a)
