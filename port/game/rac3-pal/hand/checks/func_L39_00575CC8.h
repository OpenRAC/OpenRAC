// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The multiplayer menu's main loop. What it calls sets the state (0x241128) and the end (0x2428F4), as in
   the game; the online game's state has players, their answers and the server's clock. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t online = 0x1A5CD0, game = 0x01810000u, players = 0x01811000u, id = mixed_(4);
    uint32_t present = 0, ready = 0;
    W32(0x2412DC, mixed_(4) ? mixed_(60) : 0x27), W32(0x241440, mixed_(11)), W32(0x2428F4, mixed_(12) == 0);
    W16(0x1FC36C, mixed_(2)), W16(0x1FC368, mixed_(2)), W32(0x24B804, mixed_(2)), W32(0x24B800, mixed_(2));
    W32(0x2413A0, mixed_(2)), W32(0x242914, mixed_(6) - 1u), W32(0x241A40, mixed_(2)), W32(0x1A5810, mixed_(2));
    W32(0x241120, players), W32(players, 1 + mixed_(5)), W32(0x241640, game), W32(0x10000800, mixed_(9999));
    W8(0x241A50, mixed_(3) != 0), W8(0x241A48, mixed_(3) == 0);
    W32(online + 0x170, mixed_(3)), W8(online + 0x168, mixed_(3) != 0), W32(online + 8, id), W32(online + 0xC, mixed_(5));
    W32(online + 0x128, 1000 + mixed_(9000));
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t who = mixed_(4) ? mixed_(5) : ~0u, answer = mixed_(2) ? 8 : mixed_(9), here = mixed_(2), at = 0x22F3D0 + 0xC70 * i;
        W16(game + 0xE0 + 2 * i, who), W16(game + 0xF0 + 2 * i, answer), W32(0x24CE20 + 4 * i, here ? game + 0x800 : 0);
        ready += i != 0 && who != id && who != ~0u && answer == 8, present += here;
        W16(at + 0x1A0, mixed_(2)), W16(at + 0x1A2, mixed_(3)), W16(at + 0x1A6, mixed_(2));
    }
    if (mixed_(3)) {  // all who are here have answered
        W32(players, present - ready);
    }
    W32(game + 0x178, mixed_(4) ? present : mixed_(9));
    W32(game + 0x170, R32(online + 0x128) + one_of_({mixed_(600), 601 + mixed_(600), 0u - mixed_(99)}));
    (void)a;
}

static uint32_t returns_(uint32_t at) {
    switch (at) {
        case 0x61C118: now32_(0x2412DC, mixed_(2) ? 0x27 : mixed_(60)); return 0;
        case 0x5C1F18: now32_(0x24BB44, mixed_(1000)); [[fallthrough]];
        case 0x588050:
            now32_(0x241128, mixed_(3) ? mixed_(22) - 2 : 11 + mixed_(2));
            now32_(0x2413A0, mixed_(2)), now32_(0x2428F4, mixed_(4) == 0);
            return 0;
        case 0x67C948: now32_(0x2428F4, mixed_(2)); return 0;
        case 0x5768C8: now32_(0x24BB50, mixed_(3) == 0), now32_(0x10000800, mixed_(3) ? mixed_(99999) : ~0u - mixed_(99999)); return 0;
        case 0x5BF758: now32_(0x241128, mixed_(3) ? mixed_(5) : read_now_(0x241128)); return 0;
        case 0x5BF8A8: return mixed_(3) ? 6 * mixed_(4) : mixed_(30);
        case 0x573438: return mixed_(5) != 0;
        case 0x590138: return mixed_(3) == 0;
        default: return mixed_(2);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
