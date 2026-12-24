// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The animation step: an object with up to 3 sequences of up to 5 frames and their sounds, times around whole frames. */
static void seed_(uint32_t* a) {
    uint32_t obj = 0x300000u + 0x100u * rnd(8), cls = 0x310000u, sq = 0x320000u, fr = 0x330000u;
    int k, j, n, fewest = 5;
    float speed, rate, step;
    a[0] = obj;
    W32(obj + 36, cls);
    W8(obj + 66, rnd(3));
    W8(obj + 67, rnd(3) ? (R32(obj + 66) & 0xFF) : rnd(3));
    for (k = 0; k < 3; k++) {
        uint32_t s = sq + 0x200 * k;
        W32(cls + 72 + 4 * k, s);
        n = 1 + rnd(5);
        fewest = n < fewest ? n : fewest;
        W8(s + 16, n);
        W8(s + 18, rnd(3));
        if (rnd(2)) {
            WF(s + 24, (float)(1 + rnd(8)) / 8.0f);
        } else {
            W32(s + 24, 0);
        }
        for (j = 0; j < n; j++) {
            W32(s + 28 + 4 * j, fr + 16 * j);
            WF(fr + 16 * j, (float)(1 + rnd(8)) / 4.0f);
        }
        for (j = 0; j < 8; j++) {
            W16(s + 28 + 4 * n + 4 * j, rnd(100));
            W16(s + 30 + 4 * n + 4 * j, rnd(16 * n + 8));
        }
    }
    W8(obj + 64, rnd(fewest));
    W8(obj + 65, rnd(fewest));
    speed = rnd(8) ? (float)((int)rnd(64) - 24) / 16.0f : 0.0f;
    rate = rnd(8) ? (float)(1 + rnd(16)) / 8.0f : 0.0f;
    WF(obj + 72, speed);
    WF(obj + 76, rate);
    /* A quarter of the trials land on, or just beside, a whole frame. */
    step = (R32(obj + 66) & 0xFF) == (R32(obj + 67) & 0xFF) ? speed * rate : rate;
    if (rnd(4) == 0) {
        WF(obj + 68, 1.0f - step + (float)((int)rnd(9) - 4) / 1024.0f);
    } else {
        WF(obj + 68, rnd(16) ? (float)rnd(1025) / 1024.0f : (float)((int)rnd(100) - 50) / 16.0f);
    }
    W32(obj + 88, fr + 16 * rnd(5));
    W32(obj + 92, fr + 16 * rnd(5));
    W8(obj + 108, rnd(2) ? 255 : rnd(256));
    W8(obj + 109, rnd(2) ? 255 : rnd(3));
    W8(obj + 110, rnd(4));
    W8(obj + 126, rnd(8));
    W32(0x1D9D00u, (uint32_t)next64());
}

#define SEED(a) seed_(a)
