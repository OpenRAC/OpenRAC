/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's arccosine-style curve of the boot program, in C: hand-written FPU and VU0 assembly
 * (ASM_FUNC in unit 38D478.c), in hostgen.json "ps2_float". handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

extern f32 D_001D7240[4];

/* The arccosine of x. For |x|: pi/2 - (c0 + c1 |x| + c2 x^2 + c3 |x|^3) * sqrt(1 - |x|); negated
 * when x is below zero. */
float func_0038D4A8(float x) {
    float sign = 1.0f;
    float rest;
    float x2;
    float x3;
    float sum;
    float root;

    if (x < 0.0f) {
        x = __builtin_fabsf(x);
        sign = -1.0f;
    }
    rest = 1.0f - x;
    x2 = x * x;
    root = __builtin_sqrtf(rest);
    x3 = x * x2;
    sum = D_001D7240[0] + 0.0f;
    sum = sum + x * D_001D7240[1];
    sum = sum + x2 * D_001D7240[2];
    sum = sum + x3 * D_001D7240[3];

    return sign * (1.5707964f - sum * (0.0f + root));
}
