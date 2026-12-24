/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's way into the text page, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_004028B0(s32 a, s32 b, f32 c) {
    return ((s32 (*)(s32, s32, f32))func_003922B8_004028B0)(a, b, c);
}
