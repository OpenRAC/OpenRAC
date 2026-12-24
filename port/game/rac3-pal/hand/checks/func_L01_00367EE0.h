// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Every stage of the glow.
#define SEED(a)                                                   \
    {                                                             \
        W32(0x001E1D00, rnd(4) ? 1 : rnd(3));                     \
        WF(0x001E1C64, rnd(3) ? rndf(-0.5f, 1.5f) : rnd(2));      \
        WF(0x001E1C70, rndf(0, 2));                               \
        WF(0x001E1C68, rnd(2) ? rndf(0, 3) : rndf(0, 28));        \
        WF(0x001E1C20, rndf(-1, 1));                              \
        for (uint32_t at = 0x001E1C40; at < 0x001E1C60; at += 4) { \
            WF(at, rndf(-100, 100));                              \
        }                                                         \
    }
