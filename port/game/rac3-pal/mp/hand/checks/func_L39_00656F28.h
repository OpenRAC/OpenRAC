// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A multiplayer hero in each state its update knows (guarded bytes), with the stick, the counts and the buttons
// around what the states compare them with.
#include "vector_calls.h"

inline void guarded(uint32_t q, uint32_t value) {
    const uint32_t key = 1 + rnd(200), low = static_cast<uint32_t>(next64()),
                   high = value ^ low ^ q;
    W8(q, key);

    for (uint32_t i = 0; i < 8; ++i) {
        W8(0x004997E0 + key + 1 + 255 * ((((q - key) & 7) + 5 * i) & 7),
           (i < 4 ? low : high) >> (8 * (i & 3)));
    }
}

inline void a_hero(uint32_t* a) {
    const uint32_t s = a[0];
    // One byte a state; the ones the most depends on are there twice.
    static const char states[] =
        "\x00\x01\x02\x03\x04\x06\x07\x09\x0A\x0B\x0C\x0D\x0E\x0F\x10\x11\x12\x13\x14\x15"
        "\x16\x17\x18\x19\x1A\x1B\x1D\x1F\x22\x2B\x2C\x2E\x38\x39\x64\x65\x66\x68\x69\x6F"
        "\x70\x72\x76\x78\x79\x7A\x7D\x7E\x7F\x81\x83\x85\x8E\x90\x19\x1A\x18\x18";

    for (uint32_t at = 0x2D0; at < 0x360; at += 2) {
        W16(s + at, rnd(3) ? rnd(50) : 0);
    }

    for (const uint32_t at : {0x628u, 0x2ACu, 0xFB4u, 0xFD0u, 0xB8u, 0x2476u}) {
        WF(s + at, rndf(-3, 3));
    }

    W32(s + 0x2524, arena()), W32(s + 0x2534, arena()), W32(s + 0x2544, rnd(4));
    W32(s + 0x618, rnd(4)), WF(s + 0x2468, rndf(0, 1)), W32(s + 0x13D0, rnd(3) == 0 ? arena() : 0);
    W8(s + 0x24C9, rnd(4)), W8(s + 0x46C, rnd(4));

    for (const uint32_t at : {0x1A0Bu, 0x1A0Cu, 0x1A0Eu, 0x1A0Fu, 0x1A13u, 0x1A14u, 0x1A15u}) {
        W8(s + at, rnd(3) == 0);
    }

    W8(s + 0x19E5, 0), W8(s + 0x19E6, 0);
    guarded(s + 0x19E4, static_cast<uint8_t>(states[rnd(sizeof states - 1)]));
}

#define SEED(a) a_hero(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(-3, 3)) : rnd(3) ? rnd(2) : arena())
