// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// An object of the Phoenix in one of its three states, of three kinds (0x42), with the game in
// each of the ways it asks about.
static void seed_(uint32_t* a) {
    const uint32_t me = a[0], own = 0x01850000u, kind = 0x01860000u, hero = 0x001A4BE0u;
    W32(me + 0x68, rnd(20) ? own : 0), W32(me + 0x24, kind);
    W8(me + 0x20, rnd(3)), W8(me + 0x42, rnd(3)), W8(me + 0x43, rnd(2)), W8(me + 0x60, rnd(4));
    W32(0x001D545Cu, rnd(4) ? rnd(3) : 3), W8(0x00142796u, rnd(2));
    W16(0x001CCFD0u + 0x76, rnd(3) == 0), W16(0x001CCFD0u + 0x9E, rnd(4) ? 3 : 2), W16(0x001CCFD0u + 0x98, rnd(14000));
    W32(hero + 0xC08, rnd(4)), W16(0x001A7E18u + 0x8000 + 0x4540, rnd(2));
    W16(kind + 0x44, rnd(0x10000)), W32(kind + 0x10, 1 + rnd(1000));
}
#define SEED(a) seed_(a)
