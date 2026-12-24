/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's end of a multiplayer menu's thread, whose matching C names the word it clears after its
 * address under the story's $gp (D_001E19B0_sda). Level 39 has another $gp: the word is D_L39_0024D0C0. */
#include "common.h"

extern s32 D_L39_0024D0C0;
extern s32 D_L39_0024D0F4;
extern s32 func_00126150(void);
extern s32 func_001260F0(s32, s32);
extern void func_L39_004B3B18(void);
extern void func_L01_00447450(s32);
extern void func_L39_006121B0(s32);
extern s32 func_003B43B0(s32);
extern s32 func_L39_005DBEE8(s32, s32, s32);
extern void func_L39_00681470(void);
extern void func_L39_005C1A60(s32, s32, s32);

void func_L39_0067AB38(void) {
    s32 thread;

    if (D_L39_0024D0C0 > 0) {
        func_L39_004B3B18();
    }
    thread = func_00126150();
    func_L01_00447450(thread);
    func_001260F0(thread, D_L39_0024D0F4);
    D_L39_0024D0C0 = 0;
    func_L39_006121B0(1);
    func_L39_005DBEE8(func_003B43B0(1), 0, 0);
    func_L39_00681470();
    func_L39_005C1A60(0, 0, 0x400);
}
