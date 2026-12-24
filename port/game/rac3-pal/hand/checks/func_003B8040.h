// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The memory card pages' update: each state, and in state 6 each way the dialog was answered. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    W32(0x1D8A40, mixed_(3) ? 6 : mixed_(9)), W8(0x1D8AB8, mixed_(3)), W32(0x1D4CE8, mixed_(3));
    W8(0x1D5BDC, mixed_(2)), W8(0x1D5BDD, mixed_(2)), W32(0x1D5B74, mixed_(3) == 0);
    (void)a;
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (mixed_(2) ? mixed_(999) : 0)
