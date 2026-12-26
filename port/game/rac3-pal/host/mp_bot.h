/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Bots: players the computer plays. Each is a copy of the game with no window
 * (openrac/game_copy.h) that logs in with a ticket the server gave the player who asked for it, and
 * joins that player's room. For everybody else it is a client like any other, so the match's rules
 * are the same for it.
 *
 * mp_bot.c is the copy's way into the room, mp_bot_brain.c how it plays, mp_bot_nav.c where it can
 * walk, and mp_bot_host.c what the player's own game does for its bots. docs/MP_ROOMS.md, "Bots",
 * has the whole of it. */
#ifndef OPENRAC_RAC3_MP_BOT_H
#define OPENRAC_RAC3_MP_BOT_H

#include <stdint.h>

#include "mp_net_internal.h"
#include "openrac/game_copy.h"
#include "openrac/guest.h"

/* The most bots of one player: a room of sixteen, PAL's largest, with its host. */
#define MP_BOTS_MOST 15

/* How well a bot plays. */
enum mp_bot_skill {
    MP_BOT_EASY,
    MP_BOT_NORMAL,
    MP_BOT_HARD,
    MP_BOT_SKILLS
};

/* ---- In the bot's own game (mp_bot.c) ---- */

/* Returns 1 when this game is a bot. */
int mp_bot(void);

/* Returns the bot's ticket, which the login answers the server's challenge with. */
const char* mp_bot_ticket(void);

/* Returns how well it plays. */
enum mp_bot_skill mp_bot_skill(void);

/* Returns its number among its player's bots, from 0. */
int mp_bot_number(void);

/* Gives the pads to the bot, before the game reads the first. Does nothing in a player's game. */
void mp_bot_install(void);

/* What the front end does for the bot in one update. */
enum mp_bot_wish {
    MP_BOT_WAIT,
    MP_BOT_FOLLOW, /* Ask for the way into the player's room. */
    MP_BOT_READY,  /* Say it is ready. */
    MP_BOT_AGAIN   /* Go back to the room from the results. */
};

enum mp_bot_wish mp_bot_wishes(void);

/* ---- How it plays (mp_bot_brain.c) ---- */

/* Plays one tick of a match: the buttons (active low) and the sticks of the first pad. */
void mp_bot_play(int map, uint16_t* buttons, uint8_t analog[4]);

/* Turns the bot's view, whose state is at `body`, before the game builds it. Returns 1 when this
 * game is a bot. */
int mp_bot_steer(gaddr body);

/* ---- In its player's game (mp_bot_host.c) ---- */

/* Sets how many bots this player wants in their room and how well they play. */
void mp_bots_want(int count, enum mp_bot_skill skill);

/* Returns 1 when this machine can run bots. */
int mp_bots_possible(void);

/* Returns 1 when the server of this room gives places to bots. */
int mp_bots_welcome(void);

/* Returns how many bots the server said at the login that a game here can have. */
int mp_bots_offered(void);

/* Forgets what the last server said, before the login to one. */
void mp_bots_forget(void);

/* The server says how many bots it lets this player bring. */
void mp_bots_limit(int most);

/* The server's answer to a request: a ticket, or "" when no place is free. */
void mp_bots_ticket(const char* ticket);

/* Returns 1 while this game has a bot. */
int mp_bots_run(void);

/* Returns the game of bot `number`, null while it has none. */
openrac_game_copy* mp_bots_copy(int number);

/* Starts and stops bots so that the room has those wanted; called with each network update. */
void mp_bots_frame(void);

#endif /* OPENRAC_RAC3_MP_BOT_H */
