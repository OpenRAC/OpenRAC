// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a polygon of 1 to 8 points; most near the view volume, some on its sides, w sometimes tiny or zero */
static void seed_(uint32_t* a) {
    uint32_t n = 1 + rnd(8);
    uint32_t p = a[0] & ~15u;
    a[1] = n;
    for (uint32_t i = 0; i < n; i++) {
        float w = rnd(5) ? rndf(0.5f, 4.0f) : rnd(2) ? 0.0f : rndf(-2.0f, 2.0f);
        float v[3];
        for (int k = 0; k < 3; k++) {
            switch (rnd(6)) {
                case 0:
                    v[k] = w;
                    break;
                case 1:
                    v[k] = -w;
                    break;
                case 2:
                    v[k] = rndf(-8, 8);
                    break;
                default:
                    v[k] = rndf(-1.0f, 1.0f) * w;
            }
        }
        if (!rnd(12)) {
            uint32_t k = rnd(4);
            uint32_t bits = rnd(2) ? 0x00400000u : 0x7FFFFFFFu;
            W32(p + i * 16 + k * 4, bits);
            continue;
        }
        WF(p + i * 16, v[0]);
        WF(p + i * 16 + 4, v[1]);
        WF(p + i * 16 + 8, v[2]);
        WF(p + i * 16 + 12, w);
    }
}

#define SEED(a) seed_(a)
