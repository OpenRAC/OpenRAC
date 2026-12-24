/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's choice between encrypting and decrypting, whose matching C is void: it leaves the result of the
 * function it calls last in the register, and its callers read it. Returned here. */
#include "common.h"

s32 func_L39_00504B50(s32 *ctx, s32 cipher, s32 key, s32 iv, s32 enc) {
    if (enc < 0) {
        enc = ctx[1];
    }
    if (enc != 0) {
        return ((s32 (*)(s32 *, s32, s32, s32))func_L39_004DE5D0)(ctx, cipher, key, iv);
    }
    return ((s32 (*)(s32 *, s32, s32, s32))func_L39_004DE650)(ctx, cipher, key, iv);
}
