/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's particle start with the first colour table, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_003016B0(s32 a0, u8 a1) {
    return ((s32 (*)(s32, u8 *, u8))func_L01_00301558)(a0, D_L01_001D66B0, a1);
}
