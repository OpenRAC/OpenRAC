// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// NTSC-U waits here until the movie player has stopped (0x00142430: state 2, nothing left to show).
#define SEED(a)                                                                                    \
    W32(0x00142430 + 0x15C, 2);                                                                    \
    W32(0x00142430 + 0x164, -1);                                                                   \
    W32(0x001A30B0 + 0x90 + 4 * rnd(6), rnd(2) * rnd(64))
