// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A pad's state with some frames read, and what the pad sent. */
static void seed_(uint32_t* a) {
    const uint32_t o = 0x01840000u, raw = 0x01842000u;
    a[0] = o, a[1] = raw, a[2] = rnd(4) ? 0x20 : rnd(0x21);
    for (uint32_t i = 0; i < 0x20; i++) {
        W8(raw + i, rnd(3) ? rnd(256) : 0x7F);
    }
    W8(0x001D5477u, rnd(2)), W32(0x001D5B94u, rnd(3) ? 7 : rnd(2) ? 0xFFFFFFFFu : rnd(9));
    for (uint32_t i = 0; i < 30; i++) {
        WF(o + 0x258 + 4 * i, rndf(-3, 3)), WF(o + 0x2D0 + 4 * i, rnd(3) ? rndf(0.3f, 0.85f) : rndf(0, 1.2f));
    }
    for (uint32_t i = 0; i < 0x1C0; i += 4) {
        WF(o + 0x38C + i, rnd(2) ? 0.0f : rndf(-1, 1));
    }
    W32(o + 0x34C, rnd(7)), W32(o + 0x350, rnd(8)), W32(o + 0x568, rnd(7)), W16(o + 0x18E, rnd(30)), W32(o + 0x190, rnd(31));
    W32(o + 0x1CC, rnd(4)), W32(o + 0x1AC, rnd(0x10000)), W8(o + 0x54D, rnd(20)), W8(o + 0x54E, rnd(3)), W8(o + 0x54F, rnd(3));
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) fbits(rnd(2) ? rndf(0.85f, 1.2f) : rndf(0, 1))
