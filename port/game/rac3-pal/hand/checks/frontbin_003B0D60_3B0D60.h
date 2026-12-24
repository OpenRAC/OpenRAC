// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_003B0D60: progressive or not, playing or not, a queue giving a frame in state 0, 1 or 2 (or none). The GS register reads 0 on both sides. */
static uint32_t frame_;

static void seed_() {
    W32(0x1D5520, rnd(2));
    W32(0x1DA0D0, rnd(5) != 0);
    W32(0x1DA0DC, rnd(2));
    frame_ = arena();
    W32(frame_, rnd(3));
}

#define SEED(a) seed_()
#define RETURNS(at, n, r)                                                                          \
    ((at) == 0x3B2D40u ? (rnd(6) ? frame_ : 0) : (at) == 0x12A9F0u ? (rnd(6) == 0) : rnd(8))
