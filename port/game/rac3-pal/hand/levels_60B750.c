/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's way out of the multiplayer menu, whose matching C names two globals after their addresses
 * under the story's $gp (D_001D4CEC_sda, D_001D5BCC_sda), where level 39 has another $gp. The same C with
 * level 39's addresses. The second argument of func_001264E0 is what the disc has in its register there.
 * The 6 of func_L39_0058A5D0(6) is the 60 Hz one (tables/pal60.tsv; the disc has 5). */
#include "common.h"

typedef struct S_own_0060B750 {
    u8 pad0[0x18];
    s16 h18;
    u8 pad1A[0x15C - 0x1A];
    s32 f15C;
    u8 pad160[0x164 - 0x160];
    s32 f164;
    u8 pad168[0x17C - 0x168];
    s32 f17C;
} S_own_0060B750;

typedef struct T_own_0060B750 {
    u8 pad0[7];
    u8 b7;
} T_own_0060B750;

extern void func_0038CB78(void *, s32, s32);
extern void func_L39_005BF798(s32, s32, s32, s32, s32);
extern void func_L39_005BF490(void);
extern void func_001264E0(s32, u32);
extern void func_00194BC8(s32, s32, s32, s32, s32);
extern void func_00194670(void);
extern s32 func_00193590(void);
extern void func_L39_005F3948(void);
extern void func_L39_005C1E10(void);
extern void func_00193B80(s32);
extern void func_00193B50(void);
extern void func_L39_005A61D8(void);
extern void func_L39_005A5010(void);
extern s32 func_00194B88(s32);
extern void func_L39_005C2B10(s32);
extern void func_001959F8(void);
extern void func_L39_0058A5D0(s32);
extern void func_L39_005A3D98(void);
extern void func_00194A38(s32);
extern void func_L39_005FD6F8(void);

extern u8 D_L39_0025F580[];
extern s32 D_L39_0025F740[];
extern u8 D_00225660[];
extern s32 D_001FE020[];
extern S_own_0060B750 D_001A43E0;
extern s32 D_L39_0024BB6C;
extern s32 D_L39_0024BB40;
extern s32 D_L39_002403FC;
extern s32 D_L39_002412DC;

void func_L39_0060B750(void) {
    s32 i;

    func_0038CB78(D_L39_0025F580, -1, 0x80);
    func_L39_005BF798(6, 2, 0, 0, 0);
    func_L39_005BF490();
    D_L39_0025F740[4] |= 0x80000000;
    func_001264E0(0, 0x80000000);
    func_00194BC8(2, 0, 0, 0, 0);
    func_00194670();
    func_00193590();
    func_L39_005F3948();
    func_L39_005C1E10();
    D_00225660[7] = 1;
    for (i = 0; i < 6; i++) {
        if (D_001FE020[36 + i] != 0) {
            func_00193B80(D_001FE020[36 + i]);
            func_00193B50();
            D_L39_0024BB6C = 0;
            D_001FE020[36 + i] = 0;
        }
    }
    while (D_001A43E0.f15C >= 3 || D_001A43E0.f164 >= 0) {
        func_L39_005A61D8();
        func_L39_005A5010();
    }
    if (D_001A43E0.f17C != 0) {
        D_001A43E0.f17C = 0;
    }
    if (D_001A43E0.h18 >= 0) {
        D_001A43E0.h18 = -1;
    }
    D_L39_002403FC &= ~0x200;
    func_00194B88(0);
    D_00225660[7] = 0;
    func_L39_005C2B10(1);
    while (func_00193590() != 0) {
        func_001959F8();
    }
    D_00225660[7] = 1;
    func_L39_0058A5D0(6);
    D_L39_002412DC = D_L39_0024BB40;
    func_L39_005A3D98();
    func_00194A38(0);
    D_00225660[7] = 0;
    func_L39_005FD6F8();
}
