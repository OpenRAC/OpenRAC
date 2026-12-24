// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* An explosion with some of its parts: sparks, flashes, smoke, debris, glows, a sound, a shake and a light, near the
 * camera or far from it, at a place of its own or its owner's. */
#include "called.h"
static void seed_(uint32_t* a) {
    const uint32_t owner = 0x01840000u, place = 0x01841000u;
    const float far = rnd(2) ? 3.0f : 40.0f;
    a[0] = rnd(6) ? owner : 0, a[1] = 0x01842000u, a[2] = rnd(4) ? place : 0;
    a[3] = fbits(rnd(3) ? rndf(0, 5) : 0.0f), a[4] = fbits(rndf(0, 9)), a[5] = rnd(4), a[6] = rnd(6), a[7] = rnd(4);
    a[8] = fbits(rnd(3) ? rndf(0, 3) : 0.0f), a[9] = fbits(rnd(2) ? rndf(0, 3) : 0.0f), a[10] = fbits(rndf(0, 20));
    a[11] = fbits(rndf(0.2f, 3)), a[12] = rnd(3) ? rnd(100) : 0xFFFFFFFFu;
    a[13] = fbits(rnd(3) == 0 ? 0.0f : rnd(3) ? rndf(1, 20) : -1.0f), a[14] = rnd(2), a[15] = rnd(5);
    a[16] = rnd(3) ? rnd(2) ? 0u : 0xFFFFFFFFu : rnd(3), a[17] = rnd(3) ? rnd(8) : 0, a[18] = rnd(64);
    WF(0x001DFB50u, rndf(0, 1.5f)), WF(0x001DFB4Cu, rndf(0, 1.5f));
    for (uint32_t i = 0; i < 16; i += 4) {
        WF(owner + 0x10 + i, rndf(-far, far)), WF(place + i, rndf(-far, far)), WF(0x001E29C0u + i, rndf(-far, far));
    }
}
static void called_(uint32_t at, const std::vector<uint32_t>& args) {
    if (at == 0x0040E620u) {   // a vector to a length
        vector_out_(args[0], args[1], args[2]);
    }
    if (at == 0x0040E6B8u) {
        vector_out_(args[0], args[1], args[2]);
    }
    if (at == 0x00443E10u) {   // a vector from a length and two angles
        vector_out_(args[0], 0x001E29C0u, args[1]);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind)                                                                       \
    ((kind) == 'f'                              ? fbits(rnd(2) ? rndf(0, 9) : rndf(0, 40))         \
     : (at) == 0x00443948u                      ? rnd(6)                                           \
     : (at) == 0x0040F5F0u || (at) == 0x004AABF0u ? (rnd(3) ? rnd(64) : 0xFFFFFFFFu)                 \
                                                : rnd(6))
