/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's path of a creature by number, whose matching C names the table of paths by
 * level 1's address (D_L01_0021F6C0). The function is level 3's: its own table's address here. */
#include "common.h"

extern s32 D_L03_0021D8C0[];
extern s32 func_L03_00449C80(void *moby, s32 path);

/* What func_L03_00449C80 gives for the path, 0 for no path (-1, or an empty entry). */
s32 func_L03_00449C30(void *moby, s32 index) {
    s32 path;

    if (index == -1) {
        return 0;
    }

    path = D_L03_0021D8C0[index];

    if (path == 0) {
        return 0;
    }

    return func_L03_00449C80(moby, path);
}
