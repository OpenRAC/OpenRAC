/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's choice of a creature's next move, whose matching C calls func_L02_003C5310 with
 * one argument: the routine has four, and the other three are what the registers still hold there.
 * They are passed here. */
#include "common.h"

/* Runs the move, or not while the state says to wait. */
s32 func_L02_003C5C48(u8 *moby) {
    u8 *st = D_L02_001DE184[*(s16 *)(moby + 0x84)].st;
    u16 kind;

    if (*(s16 *)(st + 0x48) == 1 && *(s16 *)(st + 0x4A) != 0) {
        return 0;
    }

    kind = *(u16 *)(st + 0x2C);

    if ((s16)kind == 11 && D_001A71C4[0] != 2) {
        return 0;
    }

    if (((s16)kind == 1 || (s16)kind == 10) && *(s16 *)(st + 0x2E) == 0 && D_001A4BE0.f36C != 0) {
        if (D_001D545C != 14 || D_001A4BE0.f280C != 13) {
            return 0;
        }
    }

    if ((s16)kind == 2 && D_001A71AC[0] != 26) {
        *(s16 *)(st + 0x2E) = 0;
    } else {
        ((void (*)(u8 *, u8 *, s32, u8 *))func_L02_003C5310)(moby, st, kind, moby);
    }

    return 0;
}
