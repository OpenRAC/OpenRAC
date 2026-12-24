/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's writing of a multiplayer menu's item, whose matching C is void: its callers
 * read what the function it calls last leaves in the result's register. Returned here. */
#include "common.h"

s32 func_L39_00510A78(S_00510A78_Obj *writer, s32 tag, S_00510A78_Ent *item) {
    s8 buf[2];
    S_00510A78_Res res;
    u32 i;

    func_L39_0050CE50(&res, item);
    for (i = 0; i < res.n; i++) {
        if (item[i].flags & 0x4000) {
            break;
        }
    }
    if (i < res.n) {
        buf[0] = tag;
        buf[1] = 0x80;
        return ((s32 (*)(void *, s8 *, s32))writer->unk1C->vt->fn0)(writer->unk1C, buf, 2);
    } else {
        return ((s32 (*)(void *, s32, s32, void *, s32))func_L39_0050CC90)(writer, tag, 0, D_L39_0046F408, 0);
    }
}
