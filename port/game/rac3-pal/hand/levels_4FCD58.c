/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's control call (OpenSSL's in the multiplayer menu), whose matching C is void: its callers
 * read what the function it calls last leaves in the result's register. Returned here. */
#include "common.h"

s32 func_L39_004FCD58(ModulusContext *obj, s32 bn, s32 op, s32 flags, s32 arg) {
    ModulusMethodTable *(*default_ctor)(void) = func_L39_004DBA08()->fC;
    ModulusMethodTable *(*chosen_ctor)(void);

    if (op == 1 && obj->f0 != 0 && !(flags & 1)) {
        chosen_ctor = func_L39_004FE608(func_L39_004FC158(bn), 2);
        if (chosen_ctor != 0) {
            obj->f0 = chosen_ctor();
        } else {
            obj->f0 = default_ctor();
        }
    }
    return ((s32 (*)(ModulusContext *, s32, s32, s32, s32))obj->f0->f18)(obj, bn, op, flags, arg);
}
