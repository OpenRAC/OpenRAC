/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's ring sprites, with the numbers of the 60 Hz patch (tables/pal60.tsv) in the helpers it
 * inlines: the ring's brightness runs on the time itself, 0 to 255, and the speeds are a 60th. */
#include "common.h"

static inline f32 pulse_60(s32 j) {
    s32 t = (D_L02_001DE4C0 + j * 20) & 0xFF;
    {
        s32 p = 255 - t;
        {
            f32 f = 0.5f - (f32)p / 255.0f;
            return fabs_asm(f);
        }
    }
}

void func_L02_003B4A98(GlowDrawMoby *self) {
    vu0_v4 pos;
    vu0_v4 vel;
    vu0_v4 w;
    vu0_v4 q;
    vu0_v4 r;
    s32 i;
    s32 j;

    func_0038D000(&pos, &D_L02_001DDF50, (u8 *)self + 0xC0);
    vec_add_ab(&pos, &pos, (u8 *)self + 0x10);
    if (func_00382468(4) == 0) {
        func_L01_00443B88(&vel, D_L02_001DDF14 * 0.016666668f, D_L02_001DDF18 * 0.016666668f);
        func_L01_0046C470(&pos, &vel, D_L02_001DDF28, D_L02_001DDF30, D_L02_001DDF24, func_00382468(0xFF) & 0xFF, 0, 0x40, 0);
        for (i = 0; i < 3; i++) {
            func_L01_00443B88(&w, D_L02_001DDF1C * 0.016666668f, D_L02_001DDF20 * 0.016666668f);
            vec_add_ab(&vel, &vel, &w);
            func_L01_0046C470(&pos, &vel, D_L02_001DDF2C, D_L02_001DDF34, D_L02_001DDF24, func_00382468(0xFF) & 0xFF, 0, 0x40, 0);
        }
    }
    vec_sub_ba(&q, D_L02_001E1280, &pos);
    func_0038CF68(&q, &q, -0.300000012f);
    func_0038CF68(&r, &q, 0.100000001f);
    vec_add_ab(&q, &q, &pos);
    for (j = 0; j < 4; j++) {
        s32 col = LERPCOL(D_L02_001DDF38, D_L02_001DDF3C, pulse_60(j));
        SPRITE(&q, col, ring_alpha(j), D_L02_001DDF4C, D_L02_001DDF48, ring_scale(self, j));
        vstep(&q, &r);
    }
}
