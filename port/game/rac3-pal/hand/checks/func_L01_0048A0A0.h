// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// func_L01_0047E4A0 returns a byte it loads (lbu): never more than 255.
#define RETURNS(at, n, kind)                              \
    (kind == 'f'              ? fbits(rndf(-10, 10))      \
     : (at) == 0x0047E4A0     ? (rnd(2) ? 0 : rnd(256))   \
     : rnd(3) == 0            ? 0                         \
                              : (rnd(2) ? rnd(8) : arena()))
