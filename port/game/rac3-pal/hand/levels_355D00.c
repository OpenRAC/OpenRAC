/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's distance to a point, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

/* The distance in space for an object in the air, else the distance in the plane. */
f32 func_L05_00355D00(O_354CC8 *o, u128_354CC8 *v) {
    u128_354CC8 t = *v;

    if (o->x68->x3DA != 0 || ((s32 (*)(O_354CC8 *))func_L05_00355B30)(o) != 0) {
        return ((f32 (*)(void *, void *))func_0038CF00)(&o->pos, &t);
    }
    return ((f32 (*)(void *, void *))func_0038CF38)(&o->pos, &t);
}
