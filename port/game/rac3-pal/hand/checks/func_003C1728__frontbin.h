// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The end of a challenge: its two kinds of board, each step of them, near the end of the step's time. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t board = 0x002D2060u, pad = 0x01810000u;
    W32(board + 0x60, mixed_(4) != 0), W32(board + 0x40, mixed_(3) != 0), W32(board + 0x48, mixed_(7));
    W32(board + 0x4C, mixed_(130)), W32(board + 0x34, mixed_(60)), WF(board + 0x30, rndf(0, 1)), WF(board + 0x50, rndf(-3, 3));
    W32(0x001D9094, 1 + mixed_(6)), W32(0x001D52FC, pad), W32(pad + 0x1C4, mixed_(0x100)), WF(0x001D9044, rndf(-1, 1));
    (void)a;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (kind == 'f' ? fbits(rndf(-3, 3)) : mixed_(3))
