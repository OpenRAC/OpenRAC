/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 * Only the translated entry points called by the ship-destination bridge. */
#pragma once
/* Stands in for game/rac1/host/rac1.h (ship_destination_unit.c includes this one first). */
#define OPENRAC_RAC1_H
#include "openrac/game_host.h"
/* Addresses and data are used as given, with no version mapping. */
#define RAC1_ADDR(a) a
#define OPENRAC_DATA(a) (a)
/* The game's builder of the ship computer's list. */
int func_00222848__game(gaddr menu);
/* The game's update of the ship computer's menu; below 0 when it closes without a choice. */
int func_0021BB90__game(gaddr menu);
/* The game's flight to `target` once the ship computer has closed. */
void func_L00_00290030__game(int target);
/* Asks for the level `target` to load (the NTSC build's request_space_load). */
void func_0022F4A0(int target);
/* The game's update of the list's planet picture (update_menu_stream_image). */
int func_002209A0__game(gaddr screen);
/* Registers an 8-bit texture and returns its TEX0 (register_8bit_texture). */
uint64_t func_00205660(int width, int height, gaddr clut, gaddr pixels, int clut_vram, int vram);
/* Sends the texture uploads waiting (flush_pending_texture_uploads). */
void func_0020C2F8(void);
/* Returns the destination the planet texts are about now; -1 for an original planet. */
int rac1_ship_destination_shown(void);
