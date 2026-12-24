/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's look-up of entry 28, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_00326D78(s32 a0) {
    return ((s32 (*)(s32, s32, s32))func_L01_0043B568)(a0, 1, 28);
}
