/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: the cutscenes' letterbox bars (DrawLetterboxBars, func_0027D900) as 2D quads
 * (docs/port/SCREEN_EFFECTS.md, section 5.2). The game's C runs once, every time: it steps the
 * bars' height and appends their packet, which the bars are read from.
 */
#include "../../common/lib/letterbox.h"

#include "game_protos.h"
#include "rac2.h"

/* Returns the height, as a part of the game's bars', of the bars that keep a cutscene in 16:9: 0 on
 * a picture that wide or wider. */
static float wide_bars(void) {
    /* The picture's rows, and a bar's once it is fully in (seen in game code: func_0027D900). */
    const float rows = 448.0f, bar_rows = 52.0f;
    /* The rows of a 16:9 picture as a part of this one's: 3/4 is 4:3 over 16:9. */
    const float shown = openrac_game_picture_wider() * 0.75f;

    return shown < 1.0f ? rows * (1.0f - shown) * 0.5f / bar_rows : 0.0f;
}

/* Runs the game's DrawLetterboxBars, which writes the bars' packet to the display list. */
void func_0027D900__game(void);

void func_0027D900(void) {
    const gaddr cursor = RAC2_LIST_CURSOR;
    const gaddr before = GREF(gaddr, cursor);

    func_0027D900__game();

    /* With cutscenes kept in 16:9 (cutscene_wide.c) the bars still slide, but the frame's zoom cuts
     * their rows off: thinner ones cover what a picture narrower than 16:9 shows past it. */
    openrac_record_letterbox(cursor, before, openrac_game_cutscenes_framed() ? wide_bars() : 1.0f);
}
