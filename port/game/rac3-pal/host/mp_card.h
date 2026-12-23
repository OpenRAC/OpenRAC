/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Who a session or a slot of the last match belongs to, in the roster the front end and the
 * match's chat share. */
#ifndef OPENRAC_RAC3_MP_CARD_H
#define OPENRAC_RAC3_MP_CARD_H

#include <stddef.h>

#include "openrac/game_host.h"

/* Returns the player of `session`, NULL when no one here has it. */
static inline const struct openrac_chat_member* mp_card_player(int32_t session) {
    for (int i = 0; session && i < openrac_online.count; ++i) {
        if (openrac_online.members[i].session == session) {
            return &openrac_online.members[i];
        }
    }
    return NULL;
}

/* Returns the player who played slot `slot` of the last match, NULL once that player has left. */
static inline const struct openrac_chat_member* mp_score_player(int slot) {
    const struct openrac_chat_member* p = mp_card_player(openrac_online.results[slot].session);
    return p && p->account == openrac_online.results[slot].account ? p : NULL;
}

#endif
