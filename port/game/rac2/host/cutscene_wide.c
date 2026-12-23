/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: its cutscenes with no letterbox bars in a wide picture, unless the player expands
 * them (the expanded_cutscenes setting). Design: docs/port/WIDE_SCENES.md.
 *
 * The game only reads here. Its bar flag (0x1B15A8) is on while a cutscene or a camera that wants
 * bars runs; DrawLetterboxBars (letterbox.c) slides the bars by it. While it is on, the frame
 * zooms the game's own 4:3 view to the picture's width (openrac_game_scene_crop): what the console
 * shows between its bars, with the bars cut off. The frame eases the zoom in and out itself. On a
 * picture narrower than 16:9 the zoom leaves rows the bars hid, which letterbox.c covers.
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

/* Above the level base, so read where the port keeps it (OPENRAC_DATA). The raw address is a
 * level's own memory, which is often not 0 in play. */
#define BARS_WANTED OPENRAC_DATA(RAC2_ADDR(0x001B15A8u))

void rac2_cutscene_widescreen_frame(void) {
    /* Off, or a 4:3 picture: the game's bars, the view as it is. */
    if (!openrac_game_cutscenes_framed()) {
        openrac_game_scene_crop(0);
        return;
    }

    /* The flight between planets has no bars, but its ship and camera are made for the 4:3 view:
     * past its sides the ship is seen to stop once it has flown out. */
    openrac_game_scene_crop(GREF(int, BARS_WANTED) != 0 || rac2_flight() >= 0);
}
