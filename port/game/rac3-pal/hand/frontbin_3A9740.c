/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's picture mode of a movie frame (the front end's; the levels' func_L01_004C5E90): the mode's
 * packet by reference, then three quadwords of its settings. The decompilation's matching C moves the
 * packet's end under one name of the global and reads it under another, which the original compiler took
 * for two: in C the settings went 16 bytes past their tag. */
#include "common.h"

extern u32 *D_001DA050; /* the end of the packet being built */
extern u8 D_00142120[]; /* the mode's packet */
extern u8 D_001D5330[]; /* the settings */
extern void func_0038CC88(void *to, void *from, s32 bytes);

void func_003A9740(void) {
    u32 *tag = D_001DA050;
    u32 *settings;

    tag[0] = 0x30000009;
    tag[1] = (u32)D_00142120;
    tag[2] = 0;
    tag[3] = 0x50000009;
    tag += 4;
    tag[0] = 0x10000003;
    tag[1] = 0;
    tag[2] = 0;
    tag[3] = 0x50000003;
    settings = tag + 4;
    D_001DA050 = settings;
    func_0038CC88(settings, D_001D5330, 0x30);
    D_001DA050 = (u32 *)((u8 *)D_001DA050 + 0x30);
}
