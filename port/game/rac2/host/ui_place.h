/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando: from the game's screen pixels to the coordinates its 2D quads are recorded in. */
#ifndef OPENRAC_RAC2_UI_PLACE_H
#define OPENRAC_RAC2_UI_PLACE_H

#include <stdint.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac2.h"

/* The offset the game adds to every 2D position (g_gsPixelOffsetX, Y), shared by every program. */
#define SCREEN_OFX GREF(int, RAC2_ADDR(0x001A7350u))
#define SCREEN_OFY GREF(int, RAC2_ADDR(0x001A7354u))

/* Returns a 12.4 x in screen pixels as the chip's coordinate, with the game's 2D offset added. */
static inline int to_screen_x(int sixteenths) {
    return sixteenths + SCREEN_OFX - 8;
}

/* Returns a 12.4 y in screen pixels as the chip's coordinate, with the game's 2D offset added. */
static inline int to_screen_y(int sixteenths) {
    return sixteenths + SCREEN_OFY - 8;
}

/* Sets q's four corners to px, py (screen pixels) with the texels us, vs. In ui_rects.c: the build
 * gives game functions their release's names in .c files only. */
void rac2_place_corners(
    openrac_game_ui_rect* q, const float px[4], const float py[4], const int us[4], const int vs[4]
);

#endif
