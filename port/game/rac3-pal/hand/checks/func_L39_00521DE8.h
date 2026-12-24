// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// An object with its data and its target, vectors of plain floats.
#define SEED(a)                                              \
    {                                                        \
        const uint32_t data = arena(), target = arena();     \
        W32(a[0] + 0x68, data);                              \
        W32(data + 0x58, target);                            \
        W16(data + 0x64, rnd(2));                            \
        for (uint32_t at = 0; at < 0x20; at += 4) {          \
            WF(data + at, rndf(-100, 100));                  \
            WF(a[0] + 0xC0 + at, rndf(-100, 100));           \
            WF((target & ~15u) + 0x23A0 + at, rndf(-100, 100)); \
        }                                                    \
    }
