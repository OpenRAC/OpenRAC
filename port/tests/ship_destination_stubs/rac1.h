/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 * Only the translated entry points called by the ship-destination bridge. */
#pragma once
/* Stands in for game/rac1/host/rac1.h (ship_destination_unit.c includes this one first). */
#define OPENRAC_RAC1_H
#include "openrac/game_host.h"
#define RAC1_ADDR(a) a
#define OPENRAC_DATA(a) (a)
int func_00222848__game(gaddr menu);
int func_0021BB90__game(gaddr menu);
void func_L00_00290030__game(int target);
void func_0022F4A0(int target);
int func_002209A0__game(gaddr screen);
uint64_t func_00205660(int width, int height, gaddr clut, gaddr pixels, int clut_vram, int vram);
void func_0020C2F8(void);
int rac1_ship_destination_shown(void);
