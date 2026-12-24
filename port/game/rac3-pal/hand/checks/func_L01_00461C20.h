// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// a particle whose update is some function's address
static void seed_(uint32_t* a) {
    uint32_t p = arena();
    a[0] = p;
    W32(p + 0x3C, 0x00400000 + rnd(64) * 8);
}

#define SEED(a) seed_(a)
