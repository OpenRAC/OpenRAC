// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// the helper is stubbed, so its amount and index are laid where the routine's frame has them
static void seed_(uint32_t*) {
    uint32_t i = rnd(8);
    WF(0x01EFFFE0, rndf(-0.25f, 1.25f));
    W32(0x01EFFFE4, i);
    W32(0x1F0740 + 128 * i + 0x50, rnd(4));
}

#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (rnd(5) != 0)
