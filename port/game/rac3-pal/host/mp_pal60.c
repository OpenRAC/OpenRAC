/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal's multiplayer executable in the game's own 60 Hz mode, as the boot program is
 * (pal60.c): its levels' load (func_L39_005A12B8) sets the speed scales by its own state word
 * (D_001A5810, the boot program's 0x00143950), through its own switch, func_L39_005BA0F8. The
 * switch always takes the 60 Hz branch; the menus' level (39) runs the load first.
 */
#include "mp/game_protos.h"

/* The multiplayer level load's 50 or 60 Hz switch: always 60 Hz. */
void mp_func_L39_005BA0F8(int fifty) {
    (void)fifty;
    mp_func_L39_005BA0F8__game(0);
}
