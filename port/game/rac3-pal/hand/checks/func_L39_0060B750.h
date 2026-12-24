// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* Leaving the multiplayer menu: up to six sounds are stopped, the memory card's work is run until it is done
   (func_L39_005A61D8 moves it on) and the disc's (func_00193590 says whether it reads). */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t card = 0x1A43E0;
    for (uint32_t i = 0; i < 6; i++) {
        W32(0x1FE0B0 + 4 * i, mixed_(2) ? mixed_(999) : 0);
    }
    W32(card + 0x15C, mixed_(20)), W32(card + 0x164, mixed_(20) - 10), W32(card + 0x17C, mixed_(3)), W16(card + 0x18, mixed_(4) - 2);
    (void)a;
}

static uint32_t returns_(uint32_t at) {
    if (at == 0x5A61D8) {
        now32_(0x1A43E0 + 0x15C, mixed_(6)), now32_(0x1A43E0 + 0x164, mixed_(3) - 2);
    }
    return mixed_(2);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
