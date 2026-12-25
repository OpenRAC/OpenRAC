/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* The Flux Rifle's scope in a picture wider than the game's (ui2d.c): the sides past its texture. */
#pragma once

#include "openrac/game_host.h"

/* One pixel of the game's 2D in the chip's 12.4. */
#define RAC3_SCOPE_PIXEL 16

/* The strip that carries `quarter`, a quarter of the scope whose first corner is the outer one, from
 * its outer edge on to the side of the view it is drawn in, which spans `left` to `right` (12.4 as
 * the quarter's corners). It shares the quarter's edge, so no line shows between them, and repeats
 * the texels along it; it goes a pixel past the side, which the half pixel the game takes from every
 * corner would leave open. 0 when the quarter reaches the side itself, as in a 4:3 picture. */
static inline int rac3_scope_side(
    const openrac_game_ui_rect* quarter, int left, int right, openrac_game_ui_rect* strip
) {
    const int outer = (int)quarter->x[0];
    const int leftward = outer < (int)quarter->x[1];
    const int side = leftward ? left : right;

    /* The half pixel alone is no side to cover. */
    if ((leftward ? outer - side : side - outer) <= RAC3_SCOPE_PIXEL) {
        return 0;
    }

    *strip = *quarter;

    /* Corners 0 and 2 go out to the side, 1 and 3 stand on the quarter's outer edge. */
    for (int i = 0; i < 4; ++i) {
        const int out = leftward ? side - RAC3_SCOPE_PIXEL : side + RAC3_SCOPE_PIXEL;

        strip->x[i] = (uint32_t)((i & 1) == 0 ? out : outer);
        strip->u[i] = quarter->u[0];
    }

    return 1;
}
