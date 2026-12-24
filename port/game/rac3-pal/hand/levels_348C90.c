/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The list of a level's settings on the Starship Phoenix (its names, and each value by its type), whose matching
 * C holds in a long the double func_00129A18 (__extendsfdf2) makes for the "%-10.2f" of a float: as C, that is
 * the number converted to an integer, which the port's sprintf then takes for a double's bits. */
#include "common.h"

extern void func_003A9440(s32, long);
extern s32 func_00381FF0(s32);
extern void func_L01_00421738(s32, s32, s32, s32, s32, s32);
extern void func_L03_00400000(s32, s32, unsigned long, s32, s32);
extern void func_11B2E8(char *, char *, ...);
extern f64 func_00129A18(f32);

__asm__(".extern D_L03_001DD568, 4");
__asm__(".extern D_L03_001DD578, 4");
__asm__(".extern D_L03_001DD57C, 4");
__asm__(".extern D_L03_001DD580, 4");
__asm__(".extern D_L03_001DD584, 4");
__asm__(".extern D_L03_001DD594, 4");
extern s32 D_L03_001DD568;
extern s32 D_L03_001DD56C;
extern s32 D_L03_001DD570;
extern s32 D_L03_001DD578;
extern s32 D_L03_001DD57C;
extern s32 D_L03_001DD580;
extern s32 D_L03_001DD584;
extern s32 D_L03_001DD58C;
extern s32 D_L03_001DD594;
extern char D_L03_001DD598[];
extern char D_L03_001DD5A0[];
extern char D_L03_001DD5A8[];
extern char D_L03_001DD5B0[];
extern s32 *D_L03_00281DA0[];
extern s32 D_L03_00281EA0[];
extern u8 D_L03_001E13C8[];

void func_L03_00348C90(char *obj) {
    char text[256];
    s32 i = 0, count = 0;
    s32 *st = *(s32 **)(obj + 0x68);
    func_003A9440(0x42, 0x8000000044LL);
    func_L01_00421738(D_L03_001DD568, D_L03_001DD56C, D_L03_001DD570, D_L03_001DD56C + D_L03_001DD578 * (st[1] < 17 ? st[1] : 16), D_L03_001DD594, 0);
    func_L03_00400000(2, 8, D_L03_001DD58C, func_00381FF0(0x1EBE), -1);
    for (; i < 64 - st[2] && count < st[1] && count < 16; i++) {
        if (!D_L03_00281DA0[i + st[2]]) continue;
        count++;
        if (D_L03_00281EA0[i]) {
            func_11B2E8(text, D_L03_001DD598, D_L03_00281EA0[i + st[2]]);
            func_L03_00400000(D_L03_001DD580, D_L03_001DD584 + i * D_L03_001DD578, D_L03_001DD58C, (s32)text, -1);
        }
        if (st[0] == i + st[2]) {
            func_11B2E8(text, D_L03_001DD5A0);
            func_L03_00400000(D_L03_001DD580 - 16, D_L03_001DD584 + i * D_L03_001DD578, 0x80008000UL, (s32)text, -1);
        }
        switch (D_L03_001E13C8[i + st[2]]) {
        case 0:
            func_11B2E8(text, D_L03_001DD5A8, *D_L03_00281DA0[i + st[2]]);
            func_L03_00400000(D_L03_001DD57C, D_L03_001DD584 + i * D_L03_001DD578, 0x80008080UL, (s32)text, -1);
            break;
        case 1:
            func_11B2E8(text, D_L03_001DD5B0, func_00129A18(*(f32 *)D_L03_00281DA0[i + st[2]]));
            func_L03_00400000(D_L03_001DD57C, D_L03_001DD584 + i * D_L03_001DD578, 0x80008080UL, (s32)text, -1);
            break;
        case 2:
            func_11B2E8(text, D_L03_001DD5A8, *(u8 *)D_L03_00281DA0[i + st[2]]);
            func_L03_00400000(D_L03_001DD57C, D_L03_001DD584 + i * D_L03_001DD578, 0x80008080UL, (s32)text, -1);
            break;
        case 3:
            func_11B2E8(text, D_L03_001DD5A8, *(s16 *)D_L03_00281DA0[i + st[2]]);
            func_L03_00400000(D_L03_001DD57C, D_L03_001DD584 + i * D_L03_001DD578, 0x80008080UL, (s32)text, -1);
            break;
        case 4:
            break;
        }
    }
}
