// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A thrown object of a player: in the air, landed (bit 2 of its state), held by what it landed on, or following a
// target (bit 4), with what its last ray hit.
#include "vector_calls.h"

inline void an_object(uint32_t* a) {
    const uint32_t o = a[0], vars = arena(), player = arena(), hit = 0x0025F740,
                   mobys[] = {0, arena(), arena(), o};
    const uint32_t other = mobys[1 + rnd(2)];

    for (uint32_t i = 0; i < 12; i += 4) {
        WF(o + 0x10 + i, rndf(-50, 50)), WF(o + 0xF0 + i, rndf(-3, 3)),
            WF(vars + i, rndf(-0.4f, 0.4f));
        WF(hit + 0x20 + i, rndf(-50, 50)), WF(hit + 0x30 + i, rndf(-50, 50)),
            WF(hit + 0x40 + i, rndf(-1, 1));
        WF(player + 0x23A0 + i, rndf(-50, 50)), WF(other + 0x10 + i, rndf(-50, 50));
    }

    const uint32_t states[] = {0, 1, 4, 4, 0x14, 0x14, 0x14};
    W8(o + 0x20, states[rnd(7)]), W32(o + 0x24, arena()), W8(o + 0x43, rnd(3)), W32(o + 0x68, vars);
    W32(o + 0xB8, rnd(3) ? arena() : hit), W8(o + 0xBC, rnd(8) == 0);
    W8(other + 0x20, rnd(4) ? 1 : 0xFD + rnd(2)), W16(other + 0x34, rnd(4) ? 0x1000 : 0),
        W16(other + 0xAA, rnd(3) ? 0x100 : 0x363);
    W32(vars + 0x34, rnd(200)), WF(vars + 0x40, rndf(0, 0.17f)), W32(vars + 0x48, rnd(3));
    W32(vars + 0x4C, rnd(2) ? other : 0), W8(vars + 0x50, rnd(3) == 0),
        W8(vars + 0x51, rnd(8) != 0), W16(vars + 0x52, rnd(3));
    W32(vars + 0x54, rnd(4) ? other : 0), W32(vars + 0x58, rnd(3)), W32(vars + 0x68, rnd(4) - 1);
    WF(vars + 0x6C, rnd(2) ? 0 : 0.5f), W16(vars + 0x7C, rnd(16) ? rnd(8) : 8);
    W32(0x0024CE20 + 4 * (rnd(8)), player);
    W32(hit + 0x18, mobys[rnd(4)]), W32(hit + 0x1C, rnd(3));
    W8(player + 0x1A14, rnd(2)), W8(player + 0x24C9, rnd(4)), W32(player + 0x2544, rnd(4)),
        W32(player + 0x2524, rnd(4) ? arena() : other);

    for (uint32_t i = 0; i < 8; ++i) {
        W32(0x0024CE20 + 4 * i, player);
    }
}

#define SEED(a) an_object(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(-2, 2)) : rnd(3) ? rnd(2) : arena())
