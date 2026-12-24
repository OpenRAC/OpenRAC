/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The boot program's cross product, in C: the decompilation has it as inline VU0 assembly. */
#include "common.h"

/* The cross product b x a, each read whole before `to` is written. The console leaves whatever its
 * vector register had in w: 0 here, as in the front end's copy (frontbin_38CE90.c). */
void func_0038D270(f32 *to, f32 *a, f32 *b) {
    f32 ax = a[0], ay = a[1], az = a[2];
    f32 bx = b[0], by = b[1], bz = b[2];

    to[0] = by * az - ay * bz;
    to[1] = bz * ax - az * bx;
    to[2] = bx * ay - ax * by;
    to[3] = 0.0f;
}
