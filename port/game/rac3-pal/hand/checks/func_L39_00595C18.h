// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A camera with plain numbers, with and without what it looks at and rides on, and a player's sticks.
inline void a_camera(uint32_t* a) {
    const uint32_t o = a[0], pad = a[1];

    for (uint32_t at = 0; at < 0x140; at += 4) {
        WF(o + at, rndf(-1, 1));
    }

    const bool still = rnd(3) == 0;

    for (const uint32_t at : {0x100, 0x104, 0x108, 0x10C}) {
        WF(pad + at, !still && rnd(4) ? rndf(-1.1f, 1.1f) : 0);
    }

    for (const uint32_t p : {a[2], a[3], a[4]}) {
        for (uint32_t at = 0; at < 16; at += 4) {
            WF((p & ~15u) + at, rndf(-20, 20));
        }
    }

    W32(pad + 0x1B0, static_cast<uint32_t>(next64()));
    W32(o + 0x80, rnd(3));
    W16(o + 0x84, rnd(12));
    W16(o + 0x86, rnd(2) * rnd(9));
    WF(o + 0x48, rndf(-0.2f, 2));
    WF(o + 0x4C, rndf(-0.2f, 2));
    W32(o + 0x8C, rnd(3) ? arena() : 0);
    WF(o + 0xB0, rnd(4) ? rndf(0, 1.5f) : 0);
    W16(o + 0xE0, rnd(64));
    W32(o + 0xE8, rnd(2) ? arena() : 0);
    W32(o + 0xEC, arena());
    const uint32_t view = rnd(4);
    W32(o + 0x12C, view);
    WF(0x0024DE80 + 0x460 * view + 0x424, rndf(0.5f, 2));
    W32(o + 0x138, rnd(2));
    a[5] = rnd(3) - 1;
    a[6] = fbits(rndf(0, 2));
}

#define SEED(a) a_camera(a)
