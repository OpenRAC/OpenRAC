// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The gun with its hero: what the hero holds (guarded), what they aim at, and the counts around the 60 Hz numbers.
#include "vector_calls.h"

inline void a_gun(uint32_t* a) {
    const uint32_t o = a[0], p = arena(), hero = arena();
    const uint32_t key = 1 + rnd(200), at = hero + 0x19E4, table = 0x004997E0;
    const uint32_t items[] = {1, 0x1D, 5, 0};
    const uint32_t low = static_cast<uint32_t>(next64()), high = items[rnd(4)] ^ low ^ at;

    for (uint32_t i = 0; i < 8; ++i) {
        W8(table + key + 1 + 255 * ((((at - key) & 7) + 5 * i) & 7),
           (i < 4 ? low : high) >> (8 * (i & 3)));
    }

    for (uint32_t i = 0; i < 12; i += 4) {
        WF(o + 0x10 + i, rndf(-50, 50)), WF(hero + 0x3B0 + i, rndf(-1, 1)),
            WF(hero + 0x1240 + i, rndf(-1, 1));
        WF(o + 0xC0 + i, rndf(-1, 1)), WF(o + 0xD0 + i, rndf(-1, 1)), WF(o + 0xE0 + i, rndf(-1, 1));
        WF(hero + 0x12B0 + i, rndf(-50, 50));
    }

    W8(o + 0x20, rnd(6) != 0), W8(o + 0x42, rnd(3)), W8(o + 0x43, rnd(3)), W8(o + 0x60, rnd(4));
    W32(o + 0x68, p), W32(p + 0x58, hero);
    W16(p + 0x50, rnd(3) - 1), W16(p + 0x52, rnd(4)), W32(p + 0x54, rnd(4) - 1);
    W16(p + 0x64, rnd(2)), W16(p + 0x66, rnd(3)), W32(p + 0x6C, rnd(26));
    W8(at, rnd(8) ? key : 0);
    W32(hero + 0x14, arena()), W32(hero + 0x30C, rnd(20)), W32(hero + 0x470, 12 + rnd(16));
    W32(hero + 0x122C, rnd(3) ? arena() : 0), W32(hero + 0x1310, rnd(2)),
        WF(hero + 0x1250, rndf(0.6f, 1.2f));
    W8(hero + 0x1A07, rnd(2)), W8(hero + 0x1A08, rnd(6) == 0), W8(hero + 0x1A14, rnd(3) != 0);
    W32(hero + 0x2530, arena()), W32(hero + 0x2534, arena());
}

// What the trigger says (8: a shot), and small numbers and places for the rest.
inline uint32_t gun_returns(uint32_t at, char kind) {
    const uint32_t shot[] = {8, 8, 4, 0, 1};
    if (at == 0x006732D0) {
        return shot[rnd(5)];
    }
    return kind == 'f' ? fbits(rndf(-2, 2)) : at == 0x00673498 ? rnd(2) : rnd(3) ? arena() : 0;
}

#define SEED(a) a_gun(a)
#define RETURNS(at, n, kind) gun_returns(at, kind)
