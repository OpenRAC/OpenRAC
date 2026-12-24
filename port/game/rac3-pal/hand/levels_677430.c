/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's choice between two handlers, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L39_00677430(void *a0) {
    if (((s32 (*)(void *))func_L39_006772B8)(a0) == 0) {
        return ((s32 (*)(void *))func_L39_005DC140)(a0);
    }
    return ((s32 (*)(void *))func_L39_005DEED8)(a0);
}
