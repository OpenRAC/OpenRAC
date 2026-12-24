/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Whether Up Your Arsenal's player details let you follow the player, whose matching C names the lobby after
 * its address under the story's $gp (D_001E2050_sda). Level 39 has another $gp: it is D_L39_0024D760. */
#include "common.h"

extern u8 *D_L39_0024D760; /* the lobby: the own clan at 0x38, the games at 0x3C, the channels at 0x4C */
extern char D_00248F10[];
extern char D_00248F18[];
extern s32 func_001200E0(u8 *, char *, s32 *, s32 *);
extern s32 func_L39_006D4380(s32, s32);
extern void func_L39_006CC120(u8 *);
extern void func_L39_006CC4F8(u8 *, s32);
extern s32 func_L39_006CC350(u8 *, s32);
extern void func_L39_006CC158(u8 *, s32);
extern u8 *func_L39_006DB750(s32 *, s32);

/* 1 for a player in a city, in a chat room of the own clan or in a room between it and another. */
s32 func_L39_006B52A0(u8 *screen) {
    u8 *lobby = D_L39_0024D760;
    s32 world = *(s32 *)(screen + 0x2B0);
    u8 settings[0x1E0];
    s32 first, second;
    s32 game, own;
    u8 *name;

    if (world < 0 || world == **(s32 **)(lobby + 0x4C) || screen[0x2B4] == 0) {
        return 0;
    }
    if (*(s32 *)(screen + 0x2AC) == 3) {
        game = func_L39_006D4380(*(s32 *)(lobby + 0x3C), world);
        if (game != 0) {
            func_L39_006CC120(settings);
            func_L39_006CC4F8(settings, game);
            world = func_L39_006CC350(settings, 2);
            func_L39_006CC158(settings, 2);
        }
    }
    name = func_L39_006DB750(*(s32 **)(lobby + 0x4C), world);
    if (name == 0) {
        return 0;
    }
    name += 0x1C;
    if (name[0] == 'H') {
        func_001200E0(name + 2, D_00248F10, &first, &second);
        return 0;
    }
    if (name[0] != 'C') {
        return 0;
    }
    switch (name[1]) {
    case 'Y':
        func_001200E0(name + 2, D_00248F10, &first, &second);
        return 1;
    case 'R':
        func_001200E0(name + 2, D_00248F10, &first, &second);
        return **(s32 **)(lobby + 0x38) == first;
    case 'C':
        func_001200E0(name + 2, D_00248F18, &first, &second);
        own = **(s32 **)(lobby + 0x38);
        return own == first || own == second;
    }
    return 0;
}
