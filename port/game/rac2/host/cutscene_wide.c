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
 */
#include <stdint.h>

#include "game_protos.h"
#include "openrac/game_host.h"
#include "rac2.h"

#define WIDESCREEN RAC2_ADDR(0x001A7BB1u)
#define CUTSCENE_ACTIVE RAC2_ADDR(0x001B15A8u)
#define CUTSCENE_BARS RAC2_ADDR(0x001B15ACu)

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
    if (outer >= 0) {
        openrac_game_full_width_view();
    }
    rac2_cutscene_widescreen_end(outer);
}
