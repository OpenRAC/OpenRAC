// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A waiting packet and the two tables of handlers, some empty, for commands in and out of range. */
static void seed_(uint32_t*) {
    uint32_t length = rnd(6) ? 12 + rnd(244) : 0, user = rnd(2);
    W32(0x153158, 0x00400000);
    W32(0x153164, 0x00500000);
    W32(0x153168, rnd(12));
    W32(0x15316C, 0x00600000);
    W32(0x153170, rnd(12));
    W8(0x00400000, length);
    W32(0x00400008, rnd(12) | (user ? 0 : 0x80000000));
    for (uint32_t i = 0; i < 12; i++) {
        W32(0x00500000 + i * 12, rnd(4) ? 0x003B0000 + 16 * i : 0);
        W32(0x00600000 + i * 12, rnd(4) ? 0x003C0000 + 16 * i : 0);
    }
}

#define SEED(a) seed_(a)
