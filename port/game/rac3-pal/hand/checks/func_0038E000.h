// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* an upright view and spheres in front of it, so all three results occur */
static void seed_(uint32_t* a) {
    for (uint32_t i = 0; i < 32; i++) {
        WF(0x225B80 + i * 4, 0.0f);
    }
    WF(0x225B80, 1);
    WF(0x225B94, 1);
    WF(0x225BA8, 1);
    WF(0x225BBC, 1);
    for (uint32_t i = 0; i < 3; i++) {
        WF(0x225BC0 + i * 4, 1);
        WF(0x225BD0 + i * 4, 1);
        WF(0x225BE0 + i * 4, 1);
    }
    WF(0x225BF0, rndf(0, 100));
    WF(0x225BF4, rndf(0, 5));
    a[0] = arena(16);
    WF(a[0], rndf(-20, 20));
    WF(a[0] + 4, rndf(-20, 20));
    WF(a[0] + 8, rndf(-5, 50));
    WF(a[0] + 12, rndf(0, 3));
    a[1] = fbits(rndf(0, 100));
}

#define SEED(a) seed_(a)
