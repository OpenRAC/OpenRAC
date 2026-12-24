/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's set-up of a multiplayer menu's writer, whose matching C is void: its callers
 * read what the function it calls last leaves in the result's register. Returned here. */
#include "common.h"

s32 func_L39_00510298(char *ctx, int sink)
{
    s32 result;

    func_L39_004F74E8(ctx + 4, 0, 0x18);
    result = func_L39_00515BD8(ctx);

    if (result == 0) {
        *(int *)(ctx + 0x1C) = sink;
    }
    return result;
}
