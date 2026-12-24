// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// A part with its limits and its swing, with and without a target of its own.
inline void swaying_part(uint32_t* a) {
    for (uint32_t at = 0; at < 0xAC; at += 4) {
        WF(a[1] + at, rndf(-3, 3));
    }

    for (const uint32_t at : {0x60, 0x64, 0x68}) {
        WF(a[1] + at, rndf(0, 4));
    }

    W32(a[1] + 0xAC, rnd(2) ? 0 : rnd(9));
    a[2] = rnd(2) ? 0 : arena();
    W32(0x001A4BE0 + 0x35C, rnd(3) ? a[0] : 0);
    W32(0x001A4BE0 + 0x360, rnd(5));
}

#define SEED(a) swaying_part(a)
