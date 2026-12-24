// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A beam from a moby to a point: its two rows of points, its timer, what it hits and what made it. */
static void seed_(uint32_t* a) {
    static const uint32_t kinds[] = {0x184E, 0x186D, 0x186B, 5};
    const uint32_t obj = 0x01810000u, state = 0x01820000u, made = 0x01830000u;
    a[0] = obj, W32(obj + 0x68, state), W32(state, 0x01840000u), W32(state + 4, 0x01850000u);
    for (uint32_t i = 0; i < 4; i++) {
        WF(obj + 0x10 + 4 * i, rndf(-90, 90)), WF(state + 0x30 + 4 * i, rndf(-90, 90)), WF(state + 8 + 4 * (i % 3), rndf(-3, 3));
    }
    W16(state + 0x1C, rnd(4) - 1), W32(state + 0x20, rnd(4) ? 0x01860000u : 0), W32(state + 0x24, rnd(0x1000000));
    W32(state + 0x40, rnd(5) ? made : 0), W16(made + 0xAA, kinds[rnd(4)]), W16(obj + 0xAA, rnd(9999));
    W8(0x001425C0u + 0x16, rnd(8)), W8(0x001425C0u + 0x47, rnd(8)), W8(0x001425C0u + 0x5F, rnd(8)), W8(0x001425C0u + 0x67, rnd(8));
    for (uint32_t at = 0x001DD410u; at <= 0x001DD434u; at += 4) {
        WF(at, rndf(-1, 1));
    }
    for (uint32_t i = 0; i < 8 * 240; i += 4) {
        WF(0x002C5600u + i, rndf(0, 90));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(-3, 3)) : rnd(4))
