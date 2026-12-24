// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Any number of the eight tables, any language, and tables with some empty entries.
#define SEED(a)                                                     \
    {                                                               \
        a[0] = rnd(20) ? rnd(8) * 1000 + rnd(60) : -rnd(3);         \
        W8(0x00143A07, rnd(8));                                     \
        for (uint32_t at = 0x00160C40; at < 0x00172000; at += 4) {  \
            W32(at, rnd(3) ? rnd(0x10000) : 0);                     \
        }                                                           \
    }
