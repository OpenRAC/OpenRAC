/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Player Details and the map HUD read the same roster. A hidden card
 * must never expose the previous public card's fields. */
#ifndef OPENRAC_RAC3_MP_CARD_H
#define OPENRAC_RAC3_MP_CARD_H

#include <stdio.h>

#include "openrac/game_host.h"

static inline const struct openrac_chat_member* mp_card_player(int32_t session) {
    for (int i = 0; session && i < openrac_online.count; ++i) {
        if (openrac_online.members[i].session == session) {
            return &openrac_online.members[i];
        }
    }
    return NULL;
}

/* No platform or input-device glyphs in the disc font. Keep these labels
 * short enough for the gutter beside a staging or results row. */
static inline void mp_card_tag(const struct openrac_player_card* card, char tag[8]) {
    static const char* const platform[] = {"W", "L", "M", "A", "?"};
    static const char* const input[] = {"X", "PS", "N", "P", "K", "T"};
    if (card->visibility == 2) {
        snprintf(tag, 8, "%s/%s", platform[card->platform], input[card->input]);
    } else {
        snprintf(tag, 8, "%s", card->visibility ? "--" : "?");
    }
}

static inline const struct openrac_chat_member* mp_score_player(int slot) {
    const struct openrac_chat_member* p = mp_card_player(openrac_online.results[slot].session);
    return p && p->account == openrac_online.results[slot].account ? p : NULL;
}

static inline void mp_card_lines(const struct openrac_player_card* card, char lines[3][64]) {
    const char* platforms[] = {"Windows", "Linux", "macOS", "Android", card->other};
    const char* inputs[] =
        {"Xbox", "PlayStation", "Switch", "Controller", "Keyboard / mouse", "Touch"};
    if (card->visibility != 2) {
        snprintf(lines[0], 64, "%s", card->visibility ? "Hidden" : "No player card");
        lines[1][0] = lines[2][0] = 0;
        return;
    }
    snprintf(lines[0], 64, "%s / %s", platforms[card->platform], inputs[card->input]);
    snprintf(lines[1], 64, "%s (%s)", card->version, card->official ? "official" : "custom");
    snprintf(lines[2], 64, "%s / mods %s", card->build, card->mods);
}

#endif
