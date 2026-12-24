// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A text of a menu page with its settings: where it is drawn, its scroll and the step of that. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t o = 0x01810000u, p = 0x01812000u, vt = 0x01814000u;
    W32(o + 8, vt), W32(vt + 0x20, 0x00100100u), W32(o + 0x2C, p), W32(o + 0x28, next64());
    WF(o + 0x20, rndf(-1, 1)), WF(o + 0x24, rndf(-1, 1)), WF(o + 0x34, rndf(0, 1));
    W32(p + 0x10, mixed_(8)), W32(p + 0x14, mixed_(8));
    W16(p + 0x18, mixed_(3) ? 0 : mixed_(200)), W16(p + 0x1A, mixed_(200));
    for (uint32_t at = 0x28; at < 0x48; at += 4) {
        WF(p + at, mixed_(3) ? rndf(-1, 1) * static_cast<float>(1 + mixed_(3)) : 0.0f);
    }
    W32(p + 0x34, next64()), W32(p + 0x38, next64());
    W16(p + 0x48, mixed_(0x80)), W16(p + 0x4C, mixed_(100)), WF(p + 0x50, rndf(0, 0.1f));
    W16(p + 0x54, mixed_(4)), W16(p + 0x56, mixed_(4)), W8(p + 0x58, mixed_(4)), W8(p + 0x59, mixed_(3)), W8(p + 0x5A, mixed_(2));
    WF(0x001D9690, rndf(-0.1f, 0.1f)), WF(0x001D9694, rndf(-0.1f, 0.1f)), WF(0x001D9698, 512), WF(0x001D969C, mixed_(2) ? 416 : 448);
    a[0] = o;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) (at == 0x003EDAF8 ? mixed_(2) : mixed_(300))
