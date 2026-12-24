/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's cubic between two values and their slopes (the front end's; the levels' func_L01_004D27C8), each
 * sum in the order the disc's code makes it: the original compiler took the decompilation's apart
 * (p0 * (1 + x) is p0 * x + p0), and the EE's floats round each step. */
#include "common.h"

extern char D_001D8798[], D_001D87B0[];
extern void func_00116F98(char *file, s32 line, char *condition);

f32 func_003AF2A0(f32 t, f32 p0, f32 m0, f32 m1, f32 p1) {
    f32 t2, t3, three, two, twice, sum;

    if (!(t >= 0.0f && t <= 1.0f)) {
        func_00116F98(D_001D8798, 0x24, D_001D87B0);
    }
    t2 = t * t;
    t3 = t2 * t;
    three = t2 * 3.0f;
    two = t2 + t2;
    twice = t3 + t3;

    sum = (twice - three) * p0;
    sum = sum + p0;
    sum = sum + m0 * ((t3 - two) + t);
    sum = sum + m1 * (t3 - t2);
    return sum + p1 * (-twice + three);
}
