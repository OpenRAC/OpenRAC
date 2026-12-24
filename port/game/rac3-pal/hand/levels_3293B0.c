/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's particles of a moby, by hand: its matching C takes a vector by value, which the console
 * passes as a pointer. The same C with the pointer, and the numbers of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"
#include "vu0.h"

void func_L05_003293B0(u8 *m, u8 *v, vu0_v4 *from) {
    vu0_v4 src = *from;
    vu0_v4 vel;
    vu0_v4 pos;
    vu0_v4 off;
    s32 i;
    s32 c;
    s32 n;
    f32 sz;
    u32 color;

    if (m[0x20] == 3 && *(f32 *)(v + 0x168) > 0.0f) {
        for (i = 0; i < 2; i++) {
            pos = *(vu0_v4 *)(m + 0x10);
            func_0038D000(&off, (vu0_v4 *)D_L05_001DC8F0_003293B0 + i, m + 0xC0);
            vec_add_ab(&pos, &pos, &off);
            func_0038CE20(&vel, m + 0xC0, *(f32 *)(v + 0x168) * D_L05_001DC91C_003293B0);
            c = func_00382498(0x10, 0x20);
            color = 0x7F000000 | ((c + 8) << 16) | (c << 8) | c;
            n = func_00382498(0, 2) - 1;
            func_L01_004669B0_003293B0(&pos, 0.25f, 0.8f, 1.01f, func_003824E0(0.5f, 0.75f) * 210000.0f, n, &vel, color, 0);
            vec_sub_ba(&off, &src, m + 0x10);
            func_0038CE20(&off, &off, 0.5f);
            vec_add_ab(&pos, &pos, &off);
            c = func_00382498(0x20, 0x40);
            color = 0x40000000 | (c << 16) | (c << 8) | c;
            sz = func_003824E0(1.0f, 1.5f) * 210000.0f;
            func_L01_004668A0_003293B0(&pos, &vel, color, 0x101010, (func_00382498(0xF, 0x14) * 5 + 2) / 5, sz);
        }
    }
}
