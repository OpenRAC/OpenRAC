/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * Prototypes of the game functions that Ratchet & Clank's water host code (game/rac1-ntsc/host/
 * water.c) calls, for the water host test, which stands in for them.
 */

#pragma once
#include "openrac/guest.h"
void game_FUN_L01_002fd0c0__game(void);
void game_FUN_L01_002f60f8__game(void);
void game_FUN_L01_002f6150__game(void);
void game_FUN_L11_0030a908__game(gaddr moby);
void game_FUN_L17_002f04d0(gaddr moby);
void game_FUN_L17_002f04d0__game(gaddr moby);
void game_FUN_L17_002f0948(gaddr moby);
void game_FUN_L17_002f0948__game(gaddr moby);
void game_FUN_L17_002f10c8(gaddr moby);
void game_FUN_L17_002f10c8__game(gaddr moby);
void game_FUN_L00_001fde98(int count, gaddr vertices, gaddr colours, gaddr uv, int mode);
void game_FUN_L00_001fde98__game(int count, gaddr vertices, gaddr colours, gaddr uv, int mode);
void game_FUN_L01_002feb28__game(void);
void game_FUN_L01_002b7fe0__game(gaddr, int);
void game_FUN_L00_002a3ec8__game(gaddr, int, int, float, float, float, float);
void game_FUN_L01_00262618__game(gaddr);
void game_FUN_L01_00309bf8__game(void);
void game_FUN_L01_00309bf8(void);

void game_FUN_L00_0025e450__game(
    gaddr,
    gaddr,
    gaddr,
    float,
    float,
    int,
    int,
    int,
    float,
    float,
    float,
    float,
    int,
    float,
    int,
    int,
    int,
    unsigned char
);
