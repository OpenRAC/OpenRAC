// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// sines and cosines in range, the axis 0, 1, 2 or other
#define RETURNS(at, n, kind) fbits(rnd(8) == 0 ? rndf(-2, 2) : rndf(-1, 1))

static void seed_(uint32_t* a) {
    a[1] = rnd(8) == 0 ? static_cast<uint32_t>(next64()) : rnd(3);
}

#define SEED(a) seed_(a)
