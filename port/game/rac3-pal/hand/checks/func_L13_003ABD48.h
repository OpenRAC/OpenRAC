// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The C names level 16's words (0x1DEF00-0x1DF020); the disc's copy in level 13 has them 0x910 lower.
#define SEED(a)                                                                                    \
    {                                                                                              \
        for (uint32_t at = 0x1DEF00; at < 0x1DF020; at += 4) {                                     \
            const uint32_t v = rnd(2) ? rnd(8) : 0;                                                \
            W32(at, v);                                                                            \
            W32(at - 0x910, v);                                                                    \
        }                                                                                          \
    }
