/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Movement and copied events between a player's game and its bots, which run on the same machine.
 * The bots hand theirs to the player's game, which hands them everybody's, and sends the server the
 * bots' in one stream. So a room full of bots costs the player's line about what one player does,
 * and the player and the bots see each other with no trip to the server between.
 *
 * A sample here is one stamped packet: the generation, the sequence, whom it is for (or, once it is
 * shared, whom it is from), then the relay kind, the flags and the message. */
#ifndef OPENRAC_RAC3_MP_BOT_LINK_H
#define OPENRAC_RAC3_MP_BOT_LINK_H

#include <stddef.h>
#include <stdint.h>

/* Takes a sample whose third word is its sender. */
typedef void (*mp_bot_link_take)(const uint8_t* sample, size_t length);

/* ---- In the bot's own game ---- */

/* Hands the bot's own sample to its player's game. */
void mp_bot_link_tell(const uint8_t* sample, size_t length);

/* Gives `take` every sample the player's game sent. */
void mp_bot_link_hear(mp_bot_link_take take);

/* ---- In its player's game ---- */

/* Forgets what waits for the server: another match, or another connection. */
void mp_bot_link_reset(void);

/* Shares a sample of `from`, which is for `target` (0 for everybody), with the bots. */
void mp_bot_link_share(int32_t from, int32_t target, const uint8_t* sample, size_t length);

/* Gives `take` every sample the bots told, shares it with the others and sends the server what is
 * new; called with each network update. */
void mp_bot_link_frame(mp_bot_link_take take);

/* The server has this bot's sample and all before it. */
void mp_bot_link_confirm(int32_t bot, uint32_t generation, uint32_t sequence);

/* Returns 1 when `session` is a bot of this game. */
int mp_bot_link_owns(int32_t session);

#endif /* OPENRAC_RAC3_MP_BOT_LINK_H */
