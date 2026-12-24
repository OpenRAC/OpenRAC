// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* func_00132100: numbers from below 1 to above 2^32, some negative, and infinities and no numbers. */
#define SEED(a)                                                                                    \
    (a[0] = (rnd(8) == 0 ? 0x80000000u : 0)                                                        \
            | (rnd(8)   ? 120 + rnd(45)                                                            \
               : rnd(2) ? 0                                                                        \
                        : 255)                                                                     \
                  << 23                                                                            \
            | (rnd(6) ? rnd(0x800000) : 0))
