/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's distance of two points, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

/* The distance in the plane when the points are less than `r` apart in height, else in space. */
f32 func_L01_004766E0(Vec4 *a0, Vec4 *a1, f32 r) {
    Vec4 a;
    Vec4 b;

    a.q = a0->q;
    b.q = a1->q;
    if (0.0f < r && __builtin_fabsf(a.f[2] - b.f[2]) < r) {
        return ((f32 (*)(Vec4 *, Vec4 *))func_0038CF38)(&a, &b);
    }
    return ((f32 (*)(Vec4 *, Vec4 *))func_0038CF00)(&a, &b);
}
