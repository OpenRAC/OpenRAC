// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The weapon vendor's menu (0x2446C0) once a row is chosen: all ammunition, ammunition by the piece and a
   weapon, bought (state 1), counted (2) and confirmed (4), with enough bolts or not. */
#include "live_memory.h"

static uint32_t slot_;  // the row that is chosen

static void seed_(uint32_t* a) {
    const uint32_t menu = 0x2446C0, pad = 0x01810000u, selected = mixed_(20), slot = menu + 0x140 + 20 * selected, id = mixed_(156);
    for (uint32_t i = 0; i < 156; i++) {
        W8(0x142CA0 + i, mixed_(3) != 0), W8(0x1425C0 + i, i), W32(0x1427F0 + 4 * i, mixed_(90));
        W16(0x2C5600 + 0xF0 * i + 0x84, mixed_(5) ? 1 + mixed_(40) : 0), W16(0x2C5600 + 0xF0 * i + 0x86, 1 + mixed_(60)), W16(0x2C5600 + 0xF0 * i + 0x8A, mixed_(100));
    }
    if (mixed_(3)) {  // room for more of the one chosen
        W32(0x1427F0 + 4 * id, mixed_(40)), W16(0x2C5600 + 0xF0 * id + 0x8A, 40 + mixed_(60)), W16(0x2C5600 + 0xF0 * id + 0x84, 1 + mixed_(20));
    }
    W32(slot, id), W8(slot + 4, mixed_(3) != 0), W8(slot + 16, mixed_(2)), W8(slot + 17, mixed_(2)), W8(slot + 18, mixed_(3) == 0);
    W32(menu + 0x5C, mixed_(3) == 0), W32(menu + 0x68, mixed_(9)), W32(menu + 0x78, mixed_(2) ? mixed_(9) : ~0u), W32(menu + 0x80, selected);
    W32(menu + 0x84, mixed_(12) ? one_of_({1, 2, 4}) : 0), W32(menu + 0x740, 1 + mixed_(24)), W32(menu + 0x754, mixed_(6) ? mixed_(900) : 0), W32(menu + 0x774, 0);
    W32(0x142660, mixed_(3) ? 200 + mixed_(5000) : mixed_(60)), W32(0x1D52FC, pad), W32(pad + 0x1C4, mixed_(5) ? 1u << one_of_({4, 6, 13, 15}) : mixed_(65536));
    W32(0x1E0F88, mixed_(60)), W32(0x1E0F8C, mixed_(60)), W32(0x1E0F90, mixed_(3) ? 0 : 0x50), W32(0x1E0F94, mixed_(3) ? mixed_(12) : mixed_(90));
    slot_ = slot;
    a[0] = 0x01812000u, a[1] = 0x01812010u;
    W8(a[0], mixed_(4) != 0), W8(a[1], mixed_(4) != 0);
}
static uint32_t returns_(uint32_t at) {
    if (at == 0x4BAA20 && mixed_(3) == 0) {  // it lists the rows again: another may be there
        now8_(slot_ + 4, 1);
    }
    return mixed_(3) ? mixed_(200) : mixed_(3000);
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) returns_(at)
