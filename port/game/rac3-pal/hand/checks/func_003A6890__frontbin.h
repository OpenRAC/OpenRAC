// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
/* A frame of a scene with up to three mobys: where it is in its block, how dark it still is, the pad, and the mobys the
   scene's sort is looked for among. */
#include "live_memory.h"

static void seed_(uint32_t* a) {
    const uint32_t scene = 0x00225700u, mobys = 0x01810000u, poses = 0x01820000u, pad = 0x01818000u, all = 0x01830000u;
    const uint32_t at = mixed_(40), kinds = 0x01819000u;
    W32(scene + 0x60, mixed_(8) == 0), W32(scene + 0x34, at), W32(scene + 0x40, at + mixed_(30)), W32(scene + 0x48, at + mixed_(4));
    W32(scene + 0x38, mixed_(3) ? mixed_(0x50) : 0x48 + mixed_(0x20)), W32(scene + 0x3C, mixed_(5)), W32(scene + 0x44, mixed_(4));
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t moby = mobys + 0x100 * i;
        W32(scene + 0x1A0 + 4 * i, moby), W32(moby + 0x68, poses + 0x1000 * i);
        W16(moby + 0xAA, one_of_({0xD54, 0, 10, 5}));
    }
    for (uint32_t i = 0; i < 0x4000; i += 4) {
        WF(poses + i, rndf(-100, 100));
    }
    WF(0x001D9BD0, mixed_(2) ? 0.0f : rndf(0, 1));
    W32(0x00142690, mixed_(2) << 16), W32(0x001D4D40, mixed_(2)), W32(0x001D545C, mixed_(2));
    W32(0x001D52FC, pad), W32(pad + 0x1A0, mixed_(2) ? 0xFu : mixed_(16)), W32(pad + 0x1A4, mixed_(2) ? 0x80u : one_of_({0, 0x800}));
    W32(0x001DA008, mixed_(2) ? kinds : 0), W16(kinds + 0xAA, one_of_({0xD54, 1})), W32(0x001D4B60, mixed_(2) ? 4 : 1);
    W32(0x001DA49C, all), W32(0x001DA4A4, all + 0x100 * mixed_(4));
    for (uint32_t i = 0; i < 4; i++) {
        W8(all + 0x100 * i + 0x20, mixed_(4) ? mixed_(0xFE) : 0xFE), W16(all + 0x100 * i + 0xAA, one_of_({0x50A, 0x50B}));
    }
    (void)a;
}
#define SEED(a) seed_(a)
#define RETURNS(at, n, kind) mixed_(3)
