// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Asking the server for the player's clan: the answer comes in a call to func_00195410, which clears the
   wait. Then the leader's and a member's ways, and the ones that fail. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t clan = 0x01810000u, lobby = 0x01811000u, account = 0x01812000u, network = 0x1A5CD0u, id = mixed_(9);
    const uint32_t unset = mixed_(3) ? mixed_(9) : ~0u;
    for (uint32_t p = kStackLow; p < kStack; p += 4) {
        W32(p, unset);
    }
    W32(0x24D760, lobby), W32(lobby + 0x30, account), W32(lobby + 0x14, mixed_(2) ? 0 : mixed_(30));
    W32(clan, id), W8(clan + 0x34, mixed_(2)), W32(clan + 0x60, mixed_(5) ? mixed_(2) : mixed_(5));
    W32(network + 0xAC, mixed_(3) ? id : mixed_(9)), W8(network + 0xA9, mixed_(2)), W32(network + 0x2DC, mixed_(9) == 0);
    a[0] = clan;
    a[1] = mixed_(3) == 0;
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x1961F8: return mixed_(20) == 0;
        case 0x6D8AD8: return mixed_(20) != 0;
        case 0x195410:
            if (mixed_(3) == 0) {
                now8_(0x01810000u + 0x5C, 0);
            }
            return 0;
        case 0x6D9328: return mixed_(4) ? 0x01813000u + 0x80 * mixed_(9) : 0;
        default: return mixed_(3);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
