// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The 50 networked units: a few that act, with or without their callbacks, on the map or past an edge of it.
inline void the_units(void) {
    const uint32_t units = 0x0033ABA0, stride = 0x44;

    for (uint32_t i = 0; i < 50; ++i) {
        const uint32_t unit = units + stride * i, object = arena();
        W32(unit, 1 + i), W32(unit + 0x1C, rnd(8) ? object : 0);
        W32(unit + 0x28, rnd(3) ? 0x00100100 : 0), W32(unit + 0x2C, rnd(3) ? 0x00100200 : 0);
        W8(unit + 0x30, rnd(2)), W8(unit + 0x31, rnd(3));

        for (uint32_t at = 0x10; at < 0x1C; at += 4) {
            WF(object + at, rnd(8) ? rndf(3, 1000) : rnd(2) ? rndf(-9, 1.9f) : rndf(1022, 2000));
        }

        W32(object + 0x68, rnd(4)), W32(object + 0x90, rnd(4)),
            W16(object + 0xAA, rnd(2) ? 0x109D : rnd(9));
    }
}

#define SEED(a) the_units()
