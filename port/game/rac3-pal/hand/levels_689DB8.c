/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Two lines of text of Up Your Arsenal's multiplayer menus, whose matching C names two globals after their
 * addresses under the story's $gp (D_001DC30A_sda, D_001DC32C_sda). Level 39 has another $gp: they are
 * D_L39_00247A1A and D_L39_00247A3C. */
#include "common.h"

extern u8 D_L39_00247A1A;  /* whether the lines are shown */
extern f32 D_L39_00247A3C; /* the first line's x */
extern s32 D_L39_003D2880[];
extern u8 D_L39_0024D850[];
extern u8 D_L39_0024D870[];
extern s32 func_00120D28(u8 *, s32, s32);
extern s32 func_L01_00516AA0(s32, s32, s32);
extern s32 func_L01_00516470(s32, f32, f32);
extern s32 func_L01_00516FD8(s32, u8 *);
extern s32 func_L01_005170B8(s32, s32);
extern s32 func_L01_00518010(s32, s32);
extern void func_003E8898(s32, f32, f32);

void func_L39_00689DB8(s32 unused, s32 text) {
    if (D_L39_00247A1A == 0) {
        return;
    }
    func_00120D28(D_L39_0024D850, text, 0x1F);
    D_L39_0024D850[0x1F] = 0;
    func_L01_00516FD8(D_L39_003D2880[0x38 / 4], D_L39_0024D850);
    func_L01_00516AA0(D_L39_003D2880[0x38 / 4], 1, 1);
    func_L01_00516470(D_L39_003D2880[0x38 / 4], D_L39_00247A3C, 0.93f);
    func_L01_00518010(D_L39_003D2880[0x38 / 4], 1);
    func_003E8898(D_L39_003D2880[0x38 / 4], 0.24f, 0.0f);
}

void func_L39_00689E58(s32 unused, s32 text, s32 colour) {
    if (D_L39_00247A1A == 0) {
        return;
    }
    func_00120D28(D_L39_0024D870, text, 0x3F);
    D_L39_0024D870[0x3F] = 0;
    func_L01_00516AA0(D_L39_003D2880[0x3C / 4], 1, 1);
    func_L01_00516FD8(D_L39_003D2880[0x3C / 4], D_L39_0024D870);
    func_L01_005170B8(D_L39_003D2880[0x3C / 4], colour);
    func_L01_00518010(D_L39_003D2880[0x3C / 4], 1);
    func_003E8898(D_L39_003D2880[0x3C / 4], 0.37f, 0.0f);
}
