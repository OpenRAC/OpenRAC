/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's load of one part of the level's data, whose matching C calls func_L39_005C29A0 with two
 * arguments: the third, the number of sectors, is the difference the code has in its register by then. */
#include "common.h"

extern u8 D_L39_0025CEC0[]; /* the loader: a row at 0x30, what to load to at 0x6C */
extern s32 D_L39_001F0A00[];
extern s32 func_L39_005C29A0(s32, s32, s32);
extern s32 func_L39_005C2B10(s32);

s32 func_L39_005A4BE8(s32 index) {
    s32 to = *(s32 *)(D_L39_0025CEC0 + 0x6C);
    u8 *table = (u8 *)D_L39_001F0A00 + 0x8000;
    s32 *row = (s32 *)(table + 0x1258 + *(s32 *)(D_L39_0025CEC0 + 0x30) * 332);
    s32 first = row[index];
    s32 count = row[index + 1] - first;

    if (count > 0) {
        func_L39_005C29A0(to, first + *(s32 *)(table + 0x121C), count);
        func_L39_005C2B10(0);
    }
    return 1;
}
