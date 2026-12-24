// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a particle: short lives, a duration, finite motion
static void seed_(uint32_t* a) {
    uint32_t p = arena();
    a[0] = p;
    W16(p + 0xA, rnd(4) == 0 ? rnd(4) : rnd(2) ? rnd(12) : static_cast<uint32_t>(next64()));
    W16(p + 0x38, rnd(8) == 0 ? 0 : 1 + rnd(200));
    for (int i = 0x10; i < 0x30; i += 4) {
        W32(p + i, pick_float());
    }
    W32(p + 0x30, static_cast<uint32_t>(next64()));
    W32(p + 0x34, static_cast<uint32_t>(next64()));
    W32(p + 0xC, pick_float());
    W32(p + 0x3C, pick_float());
}

#define SEED(a) seed_(a)
