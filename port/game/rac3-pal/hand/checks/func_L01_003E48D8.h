// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The camera's height as it follows the player: each way it follows (0 to 11) with each of the player's
   states that it goes by. For level 1's function and level 39's copy, which have their globals elsewhere. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const bool menu = ENTRY == 0x569868;
    const uint32_t camera = 0x01810000u, follow = 0x01811000u, pad = 0x01812000u, player = mixed_(2);
    const uint32_t hero = (menu ? 0x24DE80 : 0x1E2A40) + 0x460 * player + 336;
    W32(menu ? 0x24B6A4 : 0x1DF67C, mixed_(20) == 0), W32(camera + 0x70, follow), W32(camera + 0x94, player);
    W32(hero + 0x100, mixed_(6) ? one_of_({11, 11, 12, 13, 14, 15, 20, 7, menu ? 0x83u : 134u, menu ? 0x29Au : 95u}) : mixed_(140));
    W32(hero + 0x104, one_of_({2, 4, 30, 7, 7, 7})), W16(hero + 0x120, one_of_({0, 54, 55, 56, 90})), W16(hero + 0x126, mixed_(2));
    W8(hero + 0x12A, mixed_(2)), W32(hero + 0x134, pad), WF(pad + 0x104, mixed_(4) ? rndf(-1, 1) : 0.3f);
    W8(follow + 0x60 + 0xE4, mixed_(3) ? mixed_(12) : 0), W8(follow + 0x60 + 0xE5, mixed_(12));
    a[0] = camera;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) mixed_(2)
