// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* An object drawn into a picture: its mobys (up to four), its turn and the pieces the picture is shown on. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t object = 0x01810000u, corners = 0x01812000u, mobys = 0x01814000u, n = mixed_(5);
    W32(0x00225700 + 0x50, mixed_(8) ? object : 0);
    for (uint32_t i = 0; i < 0x20; i += 4) {
        WF(object + i, rndf(-3, 3));
    }
    W32(object + 0x20, corners), WF(object + 0x24, rndf(1, 256)), WF(object + 0x28, rndf(1, 256)), W32(object + 0x2C, mixed_(4)), W32(object + 0x30, mixed_(2));
    for (uint32_t i = 0; i < 4; i++) {
        W32(object + 0x40 + 4 * i, i < n ? mobys + 0x100 * i : 0);
    }
    (void)a;
}
#define SEED(a) seed_(a)
