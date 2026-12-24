// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A file with the library's state or without, and the state set up or not.
#define SEED(a)                                                           \
    {                                                                     \
        const uint32_t state = rnd(3) ? arena() : 0;                      \
        W32(a[0] + 0x54, state);                                          \
        W32((state != 0 ? state : R32(0x0013D770)) + 0x38, rnd(2) ? 1 : 0); \
    }
