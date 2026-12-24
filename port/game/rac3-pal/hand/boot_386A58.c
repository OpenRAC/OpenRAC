/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's look-up of a neighbour block (boot program), whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

/* Returns the texture block of whichever of the two places has one: the first when `half` is
 * under 0.5, else the second (func_00386980's result; the matching C is void, its callers read it). */
s32 func_00386A58(s32 x0, s32 y0, s32 z0, s32 x1, s32 y1, s32 z1, f32 half) {
    s32 found;

    if (half < 0.5f) {
        found = ((s32 (*)(s32, s32, s32))func_00386980)(x0, y0, z0);
        return found != 0 ? found : ((s32 (*)(s32, s32, s32))func_00386980)(x1, y1, z1);
    }
    found = ((s32 (*)(s32, s32, s32))func_00386980)(x1, y1, z1);
    return found != 0 ? found : ((s32 (*)(s32, s32, s32))func_00386980)(x0, y0, z0);
}
