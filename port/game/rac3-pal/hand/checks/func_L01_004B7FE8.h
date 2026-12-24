// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// an object with or without a colour slot, a class per byte 29 and a list (or none) of offsets
static void seed_(uint32_t* a) {
    uint32_t obj = a[0], cls = arena(), base = arena();
    W16(obj + 20, rnd(4) ? rnd(16) : 0xFFFF);
    W8(obj + 29, rnd(4));
    W8(obj + 31, rnd(4));
    W32(0x1E0EE4, base);
    for (int i = 0; i < 4; i++) {
        W32(0x23C500 + 4 * i, cls);
    }
    W32(cls + 52, 0x400);
    W32(cls + 52, arena());
    uint32_t list = R32(cls + 52);
    for (int i = 0; i < 4; i++) {
        uint32_t first = rnd(4) ? 0x100 + 0x40 * i : 0;
        W16(cls + 120 + 2 * i, first);
        W16(list + 0x100 + 0x40 * i, rnd(8));
        for (int j = 1; j < 12; j++) {
            W16(list + 0x100 + 0x40 * i + 2 * j, rnd(64) * 4);
        }
    }
}

#define SEED(a) seed_(a)
