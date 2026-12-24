/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's angle distance of frontbin (the front end's program), in C: hand-written FPU
 * assembly in the decompilation (ASM_FUNC in src/frontbin/38DBA0.c). Written from what the
 * routine's instructions do, operation for operation; handdiff.py checks it against hostgen's
 * translation of the retail routine. */
#include "common.h"

#define PI 3.14159274f

/* Returns how far apart two angles are, going the short way round. */
f32 func_0038DBA0(f32 a, f32 b) {
    f32 d = __builtin_fabsf(a - b);

    if (!(d < PI)) {
        d = (PI + PI) - d;
    }
    return d;
}
