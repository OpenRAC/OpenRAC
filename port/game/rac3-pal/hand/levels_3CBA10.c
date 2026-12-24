/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The Insomniac Museum's list of settings (func_L03_00348C90's, with a date too), whose matching C holds in an s32
 * the double func_00129A18 (__extendsfdf2) makes for the "%-10.2f" of a float. */
#include "common.h"

extern void func_003A9440(s32, unsigned long);
extern void func_L01_00421738(s32, s32, s32, s32, s32, s32);
extern s32 func_00381FF0(s32);
extern void func_L03_00400000(s32, s32, long, s32, s32);
extern s32 func_0011B2E8(char *, char *, ...);
extern f64 func_00129A18(f32);

__asm__(".extern D_L24_001DEAD8, 4");
__asm__(".extern D_L24_001DEAE8, 4");
__asm__(".extern D_L24_001DEAEC, 4");
__asm__(".extern D_L24_001DEAF0, 4");
__asm__(".extern D_L24_001DEAF4, 4");
__asm__(".extern D_L24_001DEB04, 4");
extern s32 D_L24_001DEAD8;
extern s32 D_L24_001DEAE8;
extern s32 D_L24_001DEAEC;
extern s32 D_L24_001DEAF0;
extern s32 D_L24_001DEAF4;
extern s32 D_L24_001DEB04;
extern s32 D_L24_001DEADC;
extern s32 D_L24_001DEAE0;
extern s32 D_L24_001DEAFC;
extern char D_L24_001DEB08[];
extern char D_L24_001DEB10[];
extern char D_L24_001DEB18[];
extern char D_L24_001DEB20[];
extern char D_L24_001DEB28[];
extern u8 D_L24_001E1BB0[];
extern void *D_L24_002A2D50[];
extern s32 D_L24_002A2E50[];

void func_L24_003CBA10(char *obj) {
    char text[256];
    int *st;
    int i, count;
    st = *(int **)(obj + 0x68);
    count = 0;
    func_003A9440(0x42, 0x8000000044UL);
    func_L01_00421738(D_L24_001DEAD8, D_L24_001DEADC, D_L24_001DEAE0, D_L24_001DEADC + D_L24_001DEAE8 * (st[1] < 17 ? st[1] : 16), D_L24_001DEB04, 0);
    func_L03_00400000(D_L24_001DEAEC, 8, D_L24_001DEAFC, func_00381FF0(0x10AA), -1);
    for (i = 0; i < 0x40 - st[2] && count < st[1] && count < 16; i++) {
        if (D_L24_002A2D50[i + st[2]]) {
            count++;
            if (D_L24_002A2E50[i]) {
                func_0011B2E8(text, D_L24_001DEB08, D_L24_002A2E50[i + st[2]]);
                func_L03_00400000(D_L24_001DEAF0, D_L24_001DEAF4 + i * D_L24_001DEAE8, D_L24_001DEAFC, (s32)text, -1);
            }
            if (st[0] == i + st[2]) {
                func_0011B2E8(text, D_L24_001DEB10);
                func_L03_00400000(D_L24_001DEAF0 - 16, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008000UL, (s32)text, -1);
            }
            switch (D_L24_001E1BB0[i + st[2]]) {
            case 0:
                func_0011B2E8(text, D_L24_001DEB18, *(int *)D_L24_002A2D50[i + st[2]]);
                func_L03_00400000(D_L24_001DEAEC, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008080UL, (s32)text, -1);
                break;
            case 1:
                func_0011B2E8(text, D_L24_001DEB20, func_00129A18(*(f32 *)D_L24_002A2D50[i + st[2]]));
                func_L03_00400000(D_L24_001DEAEC, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008080UL, (s32)text, -1);
                break;
            case 2:
                func_0011B2E8(text, D_L24_001DEB18, *(u8 *)D_L24_002A2D50[i + st[2]]);
                func_L03_00400000(D_L24_001DEAEC, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008080UL, (s32)text, -1);
                break;
            case 3:
                func_0011B2E8(text, D_L24_001DEB18, *(s16 *)D_L24_002A2D50[i + st[2]]);
                func_L03_00400000(D_L24_001DEAEC, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008080UL, (s32)text, -1);
                break;
            case 5: {
                u32 *p = (u32 *)D_L24_002A2D50[i + st[2]];
                func_0011B2E8(text, D_L24_001DEB28, *p >> 16, ((u8 *)p)[1], *p & 0xFF);
                func_L03_00400000(D_L24_001DEAEC, D_L24_001DEAF4 + i * D_L24_001DEAE8, 0x80008080UL, (s32)text, -1);
                break;
            }
            case 4:
            default:
                break;
            }
        } else if (D_L24_002A2E50[i]) {
            count++;
            func_0011B2E8(text, D_L24_001DEB08, D_L24_002A2E50[i + st[2]]);
            func_L03_00400000(D_L24_001DEAF0, D_L24_001DEAF4 + i * D_L24_001DEAE8, D_L24_001DEAFC, (s32)text, -1);
        }
    }
}
