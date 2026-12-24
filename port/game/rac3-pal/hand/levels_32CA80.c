/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's state of its own timer, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_0032CA80(void) {
    return ((s32 (*)(void *))func_L01_004CAE90)(D_L01_00276E60);
}
