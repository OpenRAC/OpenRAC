// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Half the time the state that has an update of its own.
#define SEED(a)                          \
    {                                    \
        const uint32_t state = arena();  \
        W32(a[0] + 0x40, state);         \
        W32(state + 0x184, rnd(2) ? 3 : 1); \
    }
