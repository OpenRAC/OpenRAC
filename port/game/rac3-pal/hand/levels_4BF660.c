/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's choice between two menu updates, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L01_004BF660(void) {
    if (D_L01_00244E04[0] == 0) {
        return func_L01_004BF900();
    }
    return func_L01_004BF698();
}
