/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's look-up in the first table, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_0043B548(void *p, s32 a) {
    return ((s32 (*)(void *, s32, s32))func_L01_0043B568)(p, 0, a);
}
