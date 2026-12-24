// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#define SEED(a) (W32(a[0] + 4, arena()), W32(a[0] + 8, rnd(4)), W32(a[0] + 0xC, rnd(9)), W32(a[0] + 0x10, 1 + rnd(8)))
