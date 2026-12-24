// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a moby with a sphere at 0, an alive byte, a grid word and a cached box that sometimes matches
static void seed_(uint32_t* a) {
    uint32_t p = arena();
    a[0] = p;
    W8(p + 0x20, rnd(4) == 0 ? 0x80 + rnd(128) : rnd(128));
    W32(p + 0x98, rnd(4) == 0 ? 0 : 1);
    float x = rndf(0, 1000000), y = rndf(0, 1000000), w = rndf(0, 100000);
    if (rnd(3) == 0) {
        x = rndf(0, 5000000);
    }
    if (rnd(8) == 0) {
        y = rndf(-3000000, 4000000);
    }
    WF(p, x);
    WF(p + 4, y);
    WF(p + 12, w);
    int ix = (int)x, iy = (int)y, iw = (int)w;
    uint32_t box = (((ix - iw) >> 14) & 0xFF) | ((((iy - iw) >> 14) & 0xFF) << 8)
                   | ((((ix + iw) >> 14) & 0xFF) << 16)
                   | ((uint32_t)(((iy + iw) >> 14) & 0xFF) << 24);
    W32(p + 0xA4, rnd(3) == 0 ? box : static_cast<uint32_t>(next64()));
}

#define SEED(a) seed_(a)
