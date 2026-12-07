/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Going Commando: its cutscenes with no letterbox bars in a wide picture, when the player asks for
 * it (the cutscene_widescreen setting, T-150).
 *
 * The game's 16:9 option is a byte (g_display_mode_flag, D_001A7BB1) the port keeps at 0
 * (options.c: rac2_options_frame), as other code reads it too (subtitles, the 16:9 resample, the
 * vendor's models). DrawLetterboxBars (func_0027D900, letterbox.c) counts the bars in and out
 * either way, and with the byte set draws none, as the console's own 16:9 mode does;
 * UpdateViewContext (func_0027AB40, below) frames the view as that mode does. Only around those
 * calls, and only while a cutscene runs or its bars are moving, the byte is 1.
 *
 * The game calls UpdateViewContext only when the view changes, not each frame, and keeps what it
 * built. So a wide view stays after the call: each frame marks it wide until the game builds it
 * again, and after the cutscene the view is built again with the byte off.
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

#define WIDESCREEN RAC2_ADDR(0x001A7BB1u)
/* Above the level base, so read where the port keeps them (OPENRAC_DATA). The raw address is a
 * level's own memory, which is often not 0 in play. */
#define CUTSCENE_ACTIVE OPENRAC_DATA(RAC2_ADDR(0x001B15A8u))
#define CUTSCENE_BARS OPENRAC_DATA(RAC2_ADDR(0x001B15ACu))

/* The game's view was last built with the byte set. */
static int view_wide;

/* The game's view was last built with the byte set. */
static int view_wide;

int rac2_cutscene_widescreen_begin(void) {
    if ((GREF(int, CUTSCENE_ACTIVE) == 0 && GREF(int, CUTSCENE_BARS) == 0)
        || !openrac_game_cutscene_widescreen()) {
        return -1;
    }
    const int outer = GREF(uint8_t, WIDESCREEN);
    GREF(uint8_t, WIDESCREEN) = 1;
    return outer;
}

void rac2_cutscene_widescreen_end(int outer) {
    if (outer >= 0) {
        GREF(uint8_t, WIDESCREEN) = (uint8_t)outer;
    }
}

/* UpdateViewContext (func_0027AB40): with the byte set it takes the vertical view down by 0.75 and
 * keeps the 4:3 horizontal one, for a television that stretches the picture to 16:9. The port's
 * frame then fills the width with that horizontal view, not widened (openrac_game_full_width_view):
 * the 4:3 picture's width across, its top and bottom cut, as the console showed it. */
void func_0027AB40(void) {
    const int outer = rac2_cutscene_widescreen_begin();
    func_0027AB40__game();
    view_wide = outer >= 0;
    if (view_wide) {
        openrac_game_full_width_view();
    }
    rac2_cutscene_widescreen_end(outer);
}

void rac2_cutscene_widescreen_frame(void) {
    if (!view_wide) {
        return;
    }
    /* Still in the cutscene: the next frame shows the wide view too. */
    const int outer = rac2_cutscene_widescreen_begin();
    if (outer >= 0) {
        rac2_cutscene_widescreen_end(outer);
        openrac_game_full_width_view();
        return;
    }
    /* The cutscene ended, or the setting went off: build the game's own view again. */
    view_wide = 0;
    func_0027AB40__game();
}
