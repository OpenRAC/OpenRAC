/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
#ifndef OPENRAC_RAC2_OPTIONS_LANGUAGE_H
#define OPENRAC_RAC2_OPTIONS_LANGUAGE_H

#include "openrac/game_host.h"

/* The game's text/audio index is not the console's language code. In particular, Spanish and
 * German trade places, and English is 0 in the game but 1 on the console. */
static inline int rac2_console_language(int index) {
    switch (index) {
        case 0:
            return 1;
        case 2:
            return 2;
        case 3:
            return 4;
        case 4:
            return 3;
        case 5:
            return 5;
        default:
            return 0;
    }
}

/* PAL InitOnce reads the console language after ResetSoundState, also on a return to the title.
 * Keep it in step with the player's choice before that read can overwrite the game's index. */
static inline void rac2_remember_console_language(int index) {
    const int language = rac2_console_language(index);

    if (language != 0) {
        openrac_game_language = language;
        openrac_game_set_option("game_language", language);
    }
}

#endif /* OPENRAC_RAC2_OPTIONS_LANGUAGE_H */
