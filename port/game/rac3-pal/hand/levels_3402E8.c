/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A moby's four trails of the levels, by hand: the decompilation has the function's instructions, and beside
 * them C that does the same and does not match. That C, without what it tried for the match. */
#include "common.h"
#include "vu0.h"

void func_L01_003402E8(u8 *self) {
    extern f32 func_003824E0(f32, f32);
    extern void func_00382580(void *, f32, f32);
    extern void func_0038D890(void *, void *, void *, f32);
    extern f32 func_L01_00443A18(f32, f32);
    vu0_v4 q;
    vu0_v4 dir;
    vu0_v4 t;
    vu0_v4 d[5];
    f32 sign;
    s32 i;
    vu0_v4 *dp = d;

    q = *(vu0_v4 *)(self + 0x10);
    for (i = 0; i < 4; i++) {
        if (D_L01_001E18D0[i] != 0) {
            D_L01_001E18D0[i] = D_L01_001E18D0[i] - 1;
            if (D_L01_001E18D0[i] < 0) {
                D_L01_001E18D0[i] = 0;
            }
            if (D_L01_001E18D0[i] == 0) {
                s32 j;
                s32 g;
                f32 sv;

                sv = D_L01_001DD154;
                D_L01_001E18D0[i] = 4;
                D_L01_001E18D8[i] = 0x40;
                func_00382580(&dir, sv, sv);
                sign = 1.0f;
                g = i * 80;
                D_L01_00278E20[i].p[0] = q;
                for (j = 1; j < 5; j++) {
                    vec_sub_ab(&t, &((vu0_v4 *)((u8 *)D_L01_00278E20 + g))[j - 1], &D_L01_001E29C0);
                    func_0038D890(&dir, &dir, &t, func_003824E0(0.17453292f, 0.7853982f) * sign);
                    sign = -sign;
                    vec_add_ab(&((vu0_v4 *)((u8 *)D_L01_00278E20 + g))[j], &((vu0_v4 *)((u8 *)D_L01_00278E20 + g))[j - 1], &dir);
                }
            } else {
                s32 j;

                for (j = 1; j < 5; j++) {
                    vec_sub_ab(&d[j], &D_L01_00278E20[i].p[j], &D_L01_00278E20[i].p[j - 1]);
                    dp[j].x += func_L01_00443A18(0.0f, 0.1f);
                    dp[j].y += func_L01_00443A18(0.0f, 0.1f);
                    dp[j].z += func_L01_00443A18(0.0f, 0.1f);
                }
                D_L01_00278E20[i].p[0] = q;
                for (j = 1; j < 5; j++) {
                    vec_add_ab(&D_L01_00278E20[i].p[j], &D_L01_00278E20[i].p[j - 1], &d[j]);
                }
                if (D_L01_001E18D0[i] > 0) {
                    D_L01_001E18D8[i] = 0x20;
                } else {
                    D_L01_001E18D8[i] = 0;
                }
            }
        }
    }
}
