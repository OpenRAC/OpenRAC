// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A flyer's stops: the next one, with a path to it or none, or the one it is at. */
static void seed_(uint32_t* a) {
    const uint32_t path = 0x01850000u, stops = 0x01860000u;
    a[0] = 0x01840000u, a[1] = 0x01841000u, a[2] = rnd(4);
    W32(0x001DFC80u, stops);
    for (uint32_t i = 0; i < 16; i++) {
        W32(0x0021ED80u + 4 * i, path + 0x100 * i);
    }
    for (uint32_t i = 0; i < 0x1000; i += 4) {
        WF(path + i, rndf(-30, 30)), WF(stops + i, rndf(-30, 30));
    }
    for (uint32_t i = 0; i < 0x200; i += 4) {
        W32(a[1] + i, rnd(3) ? rnd(16) : 0xFFFFFFFFu);
    }
    for (uint32_t i = 0; i < 4; i++) {
        W32(a[1] + 0x90 + 4 * i, rnd(16));
    }
    if (rnd(2)) {
        W32(a[1] + 0x15C, a[2]);
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(0, 20)) : rnd(3))
