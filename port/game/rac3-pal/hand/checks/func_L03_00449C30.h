// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// No path, an empty entry and a path.
#define SEED(a)                                          \
    {                                                    \
        a[1] = rnd(8) - 1;                               \
        W32(0x0021D8C0 + 4 * a[1], rnd(3) ? arena() : 0); \
    }
