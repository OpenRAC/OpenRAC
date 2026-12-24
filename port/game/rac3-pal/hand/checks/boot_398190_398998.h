// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* a short count (the random one ran the tags over the code), widths of both signs */
static void s398(uint32_t* a) {
    a[1] = (uint32_t)((int)rnd(30) - 2);
    for (int i = 0; i < 30 * 4; i++) {
        if (rnd(2)) {
            W32(a[0] + i * 4, (uint32_t)((int)rnd(2000) - 1000));
        }
    }
}

#define SEED(a) s398(a)
