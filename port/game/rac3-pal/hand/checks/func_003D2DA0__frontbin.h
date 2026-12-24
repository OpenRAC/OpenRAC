// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a quad inside, across or outside the view, sometimes behind the eye, the clipper running
// or, with the camera at rest, triangles cut to eight corners, or to corners that fall together
static void exact_(uint32_t* a) {
    static const float shapes[][9] = {
        {-0.25f, -0.39f, 0.1f, 3.94f, -3.73f, -2.28f, -2.25f, 3.25f, 0.23f},
        {3.83f, -3.58f, 0.99f, -3.99f, 3.22f, 0.24f, 0.53f, 0.04f, -1.21f},
        {-0.82f, 0.78f, -1.04f, 3.79f, 3.62f, -0.18f, -1.81f, -2.5f, -0.19f},
        {-2.93f, -2.55f, -0.04f, 0.68f, 2.7f, -1.57f, 1.16f, 0.03f, 0.42f},
        {0.5f, 2, 0, 0.5f, 1, 0, 0, -0.5f, 0},
        {0.5f, 2, 0, 0, -0.5f, 0, 0.5f, 1, 0},
        {0.5f, 0.5f, 0, 0.5f, 2, 0, 0.5f, 0.5f, 0},
        {0.5f, 0.5f, 0, 0.5f, 2, 0.25f, 0.5f, 0.5f, 0},
    };
    const float* shape = shapes[rnd(8)];
    for (int i = 0; i < 16; i++) {
        WF(0x222300 + i * 4, i % 5 == 0 ? 1.0f : 0.0f);
    }
    for (int k = 0; k < 4; k++) {
        WF(0x222400 + k * 4, 0);
        WF(0x1D7B00 + k * 4, k == 0 && rnd(2) ? 0.01f : 1.0f);
        WF(0x225A80 + k * 4, 1);
        WF(0x225AB0 + k * 4, 1);
    }
    for (int i = 0; i < 12; i++) {
        WF(a[0] + i / 3 * 16 + i % 3 * 4, shape[i % 9]);
    }
    a[1] = 0;
}

static void seed_(uint32_t* a) {
    W32(0x1DA050, (arena() + 0x800) & ~15u);
    bool persp = rnd(2);
    for (int i = 0; i < 16; i++) {
        WF(0x222300 + i * 4, i % 5 == 0 ? 1.0f : 0.0f);
        WF(a[1] + i * 4, i % 5 == 0 ? rndf(0.8f, 1.2f) : rndf(-0.1f, 0.1f));
    }
    if (persp) {
        WF(0x222300 + 2 * 16 + 12, 1.0f);
        WF(0x222300 + 3 * 16 + 12, rndf(-1, 3));
    } else {
        WF(0x222300 + 3 * 16 + 12, rnd(8) ? rndf(1, 4) : rndf(-4, -1));
    }
    for (int k = 0; k < 4; k++) {
        WF(0x222400 + k * 4, rndf(-0.2f, 0.2f));
        WF(0x1D7B00 + k * 4, rndf(0.3f, 1.5f));
        WF(0x1D7B10 + k * 4, rndf(1, 500));
        WF(0x225A80 + k * 4, rndf(0.6f, 1.4f));
        WF(0x225A90 + k * 4, rndf(100, 600));
        WF(0x225AB0 + k * 4, rndf(0.5f, 2.0f));
        WF(0x225AA0 + k * 4, rndf(-300, 2000));
    }
    float spread = rnd(2) ? 0.3f : 5.0f;
    float cx = rndf(-spread, spread), cy = rndf(-spread, spread), cz = rndf(-spread, spread);
    for (int i = 0; i < 4; i++) {
        WF(a[0] + i * 16, cx + rndf(-1, 1) * (rnd(2) ? 0.2f : 2.0f));
        WF(a[0] + i * 16 + 4, cy + rndf(-1, 1) * (rnd(2) ? 0.2f : 2.0f));
        WF(a[0] + i * 16 + 8, cz + rndf(-0.5f, 0.5f));
        WF(a[0] + i * 16 + 12, 1.0f);
    }
    for (int i = 0; i < 8; i++) {
        WF(a[0] + 0x50 + i * 4, rndf(-2, 2));
    }
    if (rnd(2)) {
        a[1] = 0;
    }
    if (rnd(3) == 0) {
        WF(0x1D7B00, 0.01f);
    }
    if (rnd(3) == 0) {
        exact_(a);
    }
}

#define SEED(a) seed_(a)
