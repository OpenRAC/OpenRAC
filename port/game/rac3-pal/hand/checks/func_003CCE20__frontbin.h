// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// spheres around the point, with matrices small enough for the unit box
static void seed_(uint32_t* a) {
    uint32_t point = 0x00400000;
    uint32_t count = rnd(6);
    W32(0x1DA6A8, count);
    for (int i = 0; i < 4; i++) {
        WF(point + 4 * i, i == 3 ? 1.0f : rndf(-2, 2));
    }
    for (uint32_t s = 0; s <= count; s++) {
        for (int i = 0; i < 3; i++) {
            WF(0x2FE000 + 16 * s + 4 * i, rndf(-4, 4));
        }
        WF(0x2FE000 + 16 * s + 12, rnd(3) ? rndf(0, 4) : rndf(20, 100));
        float k = rnd(2) ? 0.2f : 1.0f;
        for (int i = 0; i < 16; i++) {
            WF(0x2FE200 + 128 * s + 4 * i, rndf(-k, k));
        }
    }
    a[0] = point;
    a[1] = 0x00400100;
    a[2] = 0x00400110;
}

#define SEED(a) seed_(a)
