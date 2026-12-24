// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// What the pointers point at is floats: a small integer read as one is a denormal, which the vector
// unit takes for zero.
inline void vectors(const uint32_t* a, int pointers) {
    for (int i = 0; i < pointers; ++i) {
        for (uint32_t at = 0; at < 0x50; at += 4) {
            WF((a[i] & ~15u) + at, rnd(8) ? rndf(-100, 100) : 0);
        }
    }
}

#define SEED(a) vectors(a, 3)
