/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
#ifndef OPENRAC_RAC2_OPTIONS_LANGUAGE_H
#define OPENRAC_RAC2_OPTIONS_LANGUAGE_H

/*
 * The mapping between Going Commando's language index and the console's language code, shared by
 * the options pages and the title's language choice.
 */

#include "openrac/game_host.h"

/* The game's text/audio index is not the console's language code. In particular, Spanish and
 * German trade places, and English is 0 in the game but 1 on the console. */
static inline int rac2_console_language(int index) {
    /* An index with no console code gives 0, which the caller reads as no change. */
    switch (index) {
        case 0: /* English */
            return 1;
        case 2: /* French */
            return 2;
        case 3: /* German */
            return 4;
        case 4: /* Spanish */
            return 3;
        case 5: /* Italian */
            return 5;
        default: /* No console code */
            return 0;
    }
}

/* PAL InitOnce reads the console language after ResetSoundState, also on a return to the title.
 * Keep it in step with the player's choice before that read can overwrite the game's index. */
static inline void rac2_remember_console_language(int index) {
    const int language = rac2_console_language(index);

    /* An index with no console code leaves the stored language as it is. */
    if (language != 0) {
        openrac_game_language = language;
        openrac_game_set_option("game_language", language);
    }
}

#endif /* OPENRAC_RAC2_OPTIONS_LANGUAGE_H */
