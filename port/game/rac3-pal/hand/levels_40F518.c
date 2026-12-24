/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's float remainder of the levels' shared code, in C: hand-written VU0 assembly in
 * the decompilation (ASM_FUNC in src/levels/shared/L01_0040F518.c), written from what its
 * instructions do, operation for operation, for hostgen.json "ps2_float". */
#include "common.h"

/* a - trunc(a / b) * b, taken as the fraction of the quotient times b. */
f32 func_L01_0040F518(f32 a, f32 b) {
    f32 q = a / b;
    s32 whole;

    q = 0.0f + q;
    whole = (s32)q;
    q = q - (f32)whole;

    return q * b;
}
