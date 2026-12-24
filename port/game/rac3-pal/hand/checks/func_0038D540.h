// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* both magnitudes zero now and then */
#define SEED(a)                                                                                    \
    do {                                                                                           \
        if (rnd(8) == 0) {                                                                         \
            a[0] = rnd(2) << 31;                                                                   \
            a[1] = rnd(2) << 31;                                                                   \
        }                                                                                          \
    } while (0)
