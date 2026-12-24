// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* The window of either kind, partly faded in, with the counts it shows. */
static void seed_(void) {
    const uint32_t d = 0x002D2060u;
    W32(0x001D4BC4u, 448), W32(0x001D4BC0u, 512);
    for (uint32_t at = 0x001D9048u; at < 0x001D9084u; at += 4) {
        WF(at, rndf(0, 1));
    }
    WF(d + 0x30, rndf(0, 1)), W32(d + 0x34, rnd(4) ? rnd(300) : 0), W32(d + 0x38, rnd(300)), W32(d + 0x3C, rnd(500000));
    W32(d + 0x40, rnd(8) != 0), W32(d + 0x44, 7 + rnd(30)), W32(d + 0x48, rnd(5)), W32(d + 0x4C, rnd(200));
}
#define SEED(a) seed_()
#define RETURNS(at, n, kind) ((kind) == 'f' ? fbits(rndf(0, 60)) : rnd(300))
