// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// The class of a moby at a sensible place: particles that are there or not.
#define SEED(a)                                         \
    {                                                   \
        W32(a[0] + 0x68, arena());                      \
        W32(0x001DDA44, rnd(2));                        \
    }
#define RETURNS(at, n, kind) \
    (kind == 'f' ? fbits(rnd(4) ? rndf(-1, 1) : 0.0f) : (at) == 0x0046FB40 || (at) == 0x004660F8 ? (rnd(4) ? arena() : 0) : rnd(256))
