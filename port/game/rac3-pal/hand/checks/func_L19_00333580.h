// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A list of numbers that one's place in the table starts, ended by a number with the top bit set, and the things they
 * name, of which some are missing. */
static void seed_(uint32_t* a) {
    const uint32_t vars = 0x01840000u, items = 0x01850000u, list = 0x01860000u, spots = 0x01870000u;
    a[0] = 0x01841000u, a[1] = 0x01842000u;
    W32(a[0] + 104, vars), WF(a[0] + 24, rndf(-3, 3)), W32(vars + 912, rnd(9) ? rnd(3) : rnd(2) ? 0xFFFFFFFFu : 255);
    W32(0x001DF758u, rnd(6)), W32(0x001DF71Cu, rnd(6) ? items : 0u), W32(0x001DF800u, spots);
    for (uint32_t i = 0; i < 9; i++) {
        W32(0x0021C260u + 4 * i, rnd(8) ? list + 0x20 * i + 2 : 0);
    }
    for (uint32_t i = 0; i < 0x200; i += 2) {
        W16(list + i, rnd(16) | (rnd(4) == 0 ? 0x8000u : 0u));
    }
    for (uint32_t i = 0; i < 16; i++) {
        const uint32_t v = items + 0x8000 + 16 * i;
        W32(items + 0x100 * i + 104, v), W32(v, rnd(9)), W32(v + 4, rnd(8)), W32(v + 8, rnd(2) ? 0xFFFFFFFFu : rnd(5));
        WF(spots + 0x80 * (i % 8) + 56, rndf(-5, 5));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (rnd(3) != 0)
