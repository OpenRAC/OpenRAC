// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A band across a quad: its texture's sizes, its timer and a phase that runs either way and past both ends. */
static void seed_(uint32_t* a) {
    const uint32_t o = 0x01810000u, v = 0x01820000u;
    a[0] = o, a[1] = v;
    W32(o + 0x3C, rnd(5) - 1), WF(o + 0x38, rnd(3) ? rndf(-0.2f, 1.2f) : rndf(0, 0.05f)), WF(o + 0x34, rndf(-0.3f, 0.3f));
    WF(o + 0x24, rndf(0, 256)), WF(o + 0x28, rndf(0, 256));
    for (uint32_t i = 0; i < 16; i++) {
        WF(v + 4 * i, rndf(-90, 90)), WF(0x00222480u + 4 * (i % 4), rndf(-90, 90));
    }
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(-1, 1)) : rnd(300))
