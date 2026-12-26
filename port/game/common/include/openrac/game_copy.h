/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Copies of the running game, each a process of its own with no window and no sound
 * (program/game_copy.cpp), and what such a copy is played with: a pad the game's own host code
 * drives and a clock that can run ahead. Up Your Arsenal's bots are such copies.
 *
 * Every call belongs to the game's thread. */
#ifndef OPENRAC_GAME_COPY_H
#define OPENRAC_GAME_COPY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A copy this program started: opaque, freed by openrac_game_copy_stop. */
typedef struct openrac_game_copy openrac_game_copy;

/* Returns whether this program can start copies of itself. A phone's system does not allow it. */
int openrac_game_copy_possible(void);

/* The longest message between a game and its copy, in bytes. */
#define OPENRAC_GAME_COPY_MESSAGE 16384

/* Starts a copy with the same game data and no window, sound or mods, and an empty card.
 * `variables` is a list of NAME=VALUE texts that a null ends: the copy's only OPENRAC_ variables.
 * Returns null when the system refuses. */
openrac_game_copy* openrac_game_copy_start(const char* const* variables);

/* Sends the copy a message of `size` bytes, whole or not at all. Never waits. */
void openrac_game_copy_send(openrac_game_copy* copy, const void* message, size_t size);

/* Takes the copy's next message into `out`, which holds the longest one. Returns its size, or 0
 * when there is none. */
size_t openrac_game_copy_receive(openrac_game_copy* copy, void* out);

/* In a copy: sends the game that started it a message, and takes that game's next one. */
void openrac_game_copy_tell(const void* message, size_t size);
size_t openrac_game_copy_hear(void* out);

/* Called once by a copy itself: it takes a lower priority than the player's programs, and ends when
 * the game that started it ends. */
void openrac_game_copy_settle(void);

/* Returns 1 while the copy runs. */
int openrac_game_copy_runs(openrac_game_copy* copy);

/* Ends the copy when it still runs, and frees `copy`. Null is allowed. */
void openrac_game_copy_stop(openrac_game_copy* copy);

/* Plays port `port` in place of a controller while it is set: writes the buttons (active low) and
 * the sticks (right x, y, left x, y) and returns 1, or returns 0 for no pad. */
extern int (*openrac_game_driven_pad)(int port, uint16_t* buttons, uint8_t analog[4]);

/* While nonzero, the game does not wait for each tick's time. */
extern int openrac_game_runs_ahead;

/* While nonzero, a tick may come late by what the system's sleep does, which costs no processor
 * time to wait for. */
extern int openrac_game_naps;

/* While nonzero, nobody sees the picture: what the game draws is taken and dropped. */
extern int openrac_game_unseen;

#ifdef __cplusplus
}
#endif

#endif
