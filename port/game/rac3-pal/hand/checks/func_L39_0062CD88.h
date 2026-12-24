// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The hero's state and the guarded bytes it is read from, their tables written so that they say a
// state the function knows.
inline void guarded(uint32_t q, uint32_t table, uint32_t row, uint32_t step, uint32_t value) {
    const uint32_t key = 1 + rnd(200), first = (q - key) & 7;
    const uint32_t low = static_cast<uint32_t>(next64()), high = value ^ low ^ q;
    W8(q, key);

    for (uint32_t i = 0; i < 8; ++i) {
        W8(table + key + 1 + row * ((first + step * i) & 7), (i < 4 ? low : high) >> (8 * (i & 3)));
    }
}

inline void hero_state(uint32_t* a) {
    const uint32_t s = a[0], states[] = {0x3B, 0x70, 0x6F, 0, 0, 5};
    const uint32_t flags = rnd(3) ? 0x4000 | rnd(0x10000) : rnd(0x4000);
    W32(0x002429C0, rnd(5) == 0);
    W32(0x002429BC, rnd(3) == 0);
    W16(s + 0x2D8, rnd(4));
    W16(s + 0x2DE, rnd(8));
    W16(s + 0x33E, rnd(5) == 0);
    W8(s + 0x377, rnd(4) != 0);
    W8(s + 0x378, rnd(2));
    guarded(s + 0x19E4, 0x004997E0, 255, 5, states[rnd(6)]);
    guarded(s + 0x1A40, 0x00483A00, 0xD1, 3, flags * 0x10001);

    if (rnd(4) == 0) {
        W8(s + (rnd(2) ? 0x19E4 : 0x1A40), 0);
    }
}

#define SEED(a) hero_state(a)
