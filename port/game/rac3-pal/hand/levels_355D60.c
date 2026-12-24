/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's distance to another object, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

/* The distance in space for an object in the air, else the distance in the plane. */
f32 func_L05_00355D60(SoldierBotMoby *a0, SoldierBotMoby *a1) {
    if (a0->p68->h3DA != 0 || ((s32 (*)(SoldierBotMoby *))func_L05_00355B30)(a0) != 0) {
        return ((f32 (*)(f32 *, f32 *))func_0038CF00)(a0->v10, a1->v10);
    }
    return ((f32 (*)(f32 *, f32 *))func_0038CF38)(a0->v10, a1->v10);
}
