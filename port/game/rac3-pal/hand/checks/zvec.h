// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* one trial in four: a zero source vector, to reach the zero-length path */
static void zv(uint32_t* a) {
    if (!rnd(4)) {
        uint32_t p = a[1] & ~15u;
        W32(p, 0);
        W32(p + 4, rnd(2) ? 0x80000000u : 0);
        W32(p + 8, 0);
    }
}

#define SEED(a) zv(a)
