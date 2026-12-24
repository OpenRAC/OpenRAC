/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's memory card pages, once a frame. The matching C calls func_003B53E0 without its
 * argument, which hostgen fills in from this function's own. The disc hands on what the register
 * holds there. Nothing reads it; it is written out so that the calls are the same. */
#include "common.h"

extern s32 D_001D8A40;
extern u8 D_001D8AB8;
extern s32 D_001D4CE8;
extern s32 D_001D5B74;
extern u8 D_001D5BDC;
extern u8 D_001D5BDD;
extern void func_003B7FB8(void);
extern void func_00382498(void);
extern void func_00382490(void);
extern void func_003B7F80(s32 page);
extern void func_003B7ED8(void);
extern void func_003B87E8(void);
extern void func_003931D0(s32 a, s32 b);
extern s32 func_003B53E0(s32 unused);
extern s32 func_003B5388(void);
extern s32 func_00381BD0(void);
extern s32 func_00381C18(void);
extern s32 func_003BB4B8(s32 a);
extern s32 func_003BB478(void);
extern void func_003BB480(void);
extern s32 func_003E8780(s32 page);
extern void func_003E73B0(s32 page);

void func_003B8040(s32 page) {
    func_003B7FB8();
    func_00382498();

    if (D_001D8A40 != 0) {
        func_00382490();
    }

    switch (D_001D8A40) {
    case 0:
        func_003B7F80(page);
        break;
    case 1:
        func_003B7ED8();
        break;
    case 2:
    case 3:
        func_003B87E8();
        break;
    case 4:
    case 5:
        D_001D8A40 = 0;
        break;
    case 6: /* the dialog is answered */
        if (D_001D5BDD != 0 && D_001D8AB8 != 0 && D_001D4CE8 == 1) {
            func_003931D0(1, 1);
        } else {
            if (D_001D5BDD != 0) {
                D_001D8A40 = 0;
                /* The switch leaves its place in the code in the register, the test of D_001D4CE8 a 1. */
                func_003E8780(func_003B53E0(D_001D8AB8 != 0 ? 1 : 0x003B80D0));
            } else if (D_001D5BDC != 0) {
                func_003E8780(func_003B5388());
            } else if (D_001D5B74 != 0 || func_003BB4B8(1) != 0) {
                func_003E8780(func_00381BD0());
            } else {
                func_003E8780(func_00381C18());
            }

            func_003E73B0(page);
        }

        D_001D8AB8 = 0;
        break;
    }

    if (func_003BB478() != 0 && D_001D8A40 != 6) {
        func_003BB480();
        func_003E73B0(page);

        if (D_001D5BDC == 0) {
            func_003E8780(func_00381BD0());
        }
    }
}
