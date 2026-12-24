/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's set-up of a particle, by hand: its matching C takes a vector by value, which the console
 * passes as a pointer. The same C with the pointer, and the number of the 60 Hz patch (tables/pal60.tsv). */
#include "common.h"

void func_L13_0044DB78(u128_t *pos, s32 kind, V4_0044DB78 *vec, f32 scale) {
    /* The console copies the vector before it asks for the particle. */
    V4_0044DB78 speed = *vec;
    u8 *p = func_L01_004618E0(0x49);
    f32 f;
    s32 c;

    if (p != 0) {
        f = 0.0f;
        c = 0;
        switch (kind) {
        case 0:
            f = 0.12f;
            func_003824E0(0.25f, 0.25f);
            c = 0x20;
            break;
        case 1:
            f = 0.5f;
            func_003824E0(1.0f, 1.0f);
            c = 0xD;
            break;
        }
        *(s16 *)(p + 0xA) = 55;
        *(u32 *)(p + 4) = (c << 24) | 0xFFFFFF;
        p[9] = 0x24;
        p[3] = 0x48;
        p[1] = 0;
        p[2] = D_L13_0021F038[1][kind];
        *(f32 *)(p + 0xC) = f * 210000.0f;
        p[8] = (s32)func_003824E0(0.0f, 360.0f);
        *(u128_t *)(p + 0x10) = *pos;
        *(V4_0044DB78 *)(p + 0x20) = speed;
        *(f32 *)(p + 0x2C) = scale;
    }
}
