// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A boss's gun: mobys lie at multiples of 256 (the C's vectors need 16), and every state of it.
inline void a_gun(uint32_t* a) {
    const uint32_t m = a[0], v = arena(), motion = arena(), slot = rnd(4);
    const uint32_t base = kArena + 0x2000 + 0x100 * rnd(0xE00), gun = base + (slot << 8);
    const auto turn = [] { return rnd(3) ? 0.0f : rndf(-0.06f, 0.06f); };
    W32(m + 0x68, v);
    W8(m + 0xBC, rnd(2) ? 9 : rnd(12));
    W32(0x001E009C, base);
    W32(v + 0x758, rnd(30) ? slot : -1);
    WF(v + 0x30, rnd(5) ? rndf(0, 9) : 0);
    W32(v + 0x6D0, motion);
    W16(v + 0x78E, rnd(2) ? 0 : rnd(6));
    W16(v + 0x7AC, rnd(60));
    W32(v + 0x7A8, 0);
    W8(v + 0x7AE, rnd(6) == 0);
    W8(v + 0x7AF, rnd(3) ? 0 : 1 + rnd(20));
    WF(motion + 0xD8, turn());
    W16(motion + 0x128, rnd(2));
    W16(motion + 0x12A, rnd(4) ? 0 : rnd(24));
    WF(motion + 0x138, turn());
    W8(gun + 0x20, rnd(11));
    W8(gun + 0x60, rnd(4));
    W16(gun + 0x96, rnd(60));
}

#define SEED(a) a_gun(a)
