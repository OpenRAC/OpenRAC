// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A grid of 64 by 64 cells, a few volumes in each cell and a point inside the grid or just past it. */
static void seed_(uint32_t* a) {
    const uint32_t grid = 0x01840000u;
    const int x = static_cast<int>(rnd(rnd(6) ? 8 : 70)) - (rnd(8) == 0), y = static_cast<int>(rnd(3)) - (rnd(8) == 0);
    W32(0x001DF840u, grid);
    a[0] = 0x01870000u, a[1] = fbits(rndf(0, 3));
    WF(a[0], x * 16.0f + rndf(0, 15)), WF(a[0] + 4, y * 16.0f + rndf(0, 15)), WF(a[0] + 8, rndf(-5, 5));
    for (uint32_t i = 0; i < 3 * 64 + 8; i++) {
        W32(grid + 4 * i, rnd(5) ? 0x8000 + 0x100 * (i % 32) : 0);
    }
    for (uint32_t i = 0; i < 0x2100; i += 0x100) {
        W32(grid + 0x8000 + i, rnd(5));
        for (uint32_t j = 0x10; j < 0x100; j += 4) {
            WF(grid + 0x8000 + i + j, rndf(-20, 130));
        }
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(0, 100)) : rnd(3) == 0)
