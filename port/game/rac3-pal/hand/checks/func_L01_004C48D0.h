// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A list of rows that scrolls: up to 42, a third of them without an item, scrolled far enough that rows are
   on either side of the window's middle and past its edges. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t menu = 0x2446C0;
    W32(menu + 4, mixed_(999)), W32(menu + 0x6C, mixed_(3) ? mixed_(1200) - 500 : 0);
    W32(menu + 0x80, mixed_(42)), W32(menu + 0x740, mixed_(43));
    for (uint32_t i = 0; i < 42; i++) {
        W32(menu + 0x140 + 36 * i, mixed_(3)), W32(menu + 0x15C + 36 * i, static_cast<uint32_t>(next64()) >> 8);
    }
    WF(0x1E0FD0, rndf(0.5f, 1.5f)), W32(0x1DAE44, mixed_(448)), W32(0x143950, mixed_(2));
    (void)a;
}
#define SEED(a) seed_(a)
