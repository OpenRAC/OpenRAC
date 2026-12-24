/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's pulse between two colours, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

/* Steps the pulse's angle and returns the colour between `b` and `c` at its sine. */
s32 func_L01_00451D38(f32 *a, s32 b, s32 c, f32 step) {
    f32 t = func_0038D0B0(*a) * 0.5f + 0.5f;

    *a = func_0038DAB8(*a, step);
    return ((s32 (*)(s32, s32, f32))func_0038DBD8)(b, c, t);
}
