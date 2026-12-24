// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// nothing left, one part left or several
#define SEED(a) W32(a[1], rnd(3) == 0 ? 0 : rnd(2) ? rnd(0x10000) : 0xFFFF + rnd(0x30000))
