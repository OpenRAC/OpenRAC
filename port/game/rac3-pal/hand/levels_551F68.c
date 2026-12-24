/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A multiplayer trail's start, by hand: the console has the count's reciprocal as a number its compiler
 * rounded, and the division here rounds down. The same C with that number, for the count of the 60 Hz patch
 * (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_L39_00551F68(u8 *a0) {
    u8 *st = *(u8 **)(a0 + 0x68);
    E_00551F68 *e = (E_00551F68 *)D_L39_003C1020 + st[0x3A];
    vu0_v4 fwd;
    vu0_v4 up;
    vu0_v4 side;
    s32 count;

    func_0038CF68(&fwd, st, 1.0f);
    *(u128_00551F68 *)&up = 0;
    up.z = 1.0f;
    up.w = 1.0f;
    func_0038CE90(&side, &fwd, &up);
    func_0038CF68(&side, &side, 1.0f);
    func_0038CE90(e->v40, &side, &fwd);
    e->v30 = *(u128_00551F68 *)&fwd;
    e->v0 = *(u128_00551F68 *)(a0 + 0x10);
    vec_add_ab(&e->v10, a0 + 0x10, st);
    e->v20 = *(u128_00551F68 *)&e->v10;
    count = 40;
    e->h50 = 1;
    e->h52 = count;
    e->f5C = 0.025f;
    e->i58 = 0;
    e->i54 = 0;
}
