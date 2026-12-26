/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The state a game's 2D layer is drawn with, followed where the game sets it: its host C tells of
 * each setting, and a quad records what holds then (ui_quad.h). The games set it by the names and
 * words of their console's graphics chip; they are read into native values here, once, and go no
 * further. */
#ifndef OPENRAC_LIB_UI_STATE_H
#define OPENRAC_LIB_UI_STATE_H

#include <stdint.h>

#include "openrac/guest.h"
#include "openrac/material.h"
#include "openrac/ui_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Reads the game's blend word into `material`'s terms. 0 when the word names an operand that does
 * not exist, which is read as zero. */
int openrac_game_blend(uint64_t word, openrac_material* material);

/* Reads the game's word of the alpha test and the depth test into `material`. */
void openrac_game_tests(uint64_t word, openrac_material* material);

/* The game sets `name` to `word` for what it draws next: the 2D layer and the world's strips
 * (strip_state.h). Names that change nothing of either are passed over. */
void openrac_ui_state_set(uint32_t name, uint64_t word);

/* A routine of the game has sent the packets from `from` to `to` of its display list: the settings in
 * them are taken, in order, and the view a strip program is sent (strip_state.h). */
void openrac_ui_state_sent(gaddr from, gaddr to);

/* A routine of the game that sends settings itself between its draws, or before draws that come
 * after it, starts at `from` of the display list (follow) and is done at `to` (followed). A draw
 * then takes what was sent up to its place `to` (catch_up). What is sent after the routine is taken
 * too, until another one starts. */
void openrac_ui_state_follow(gaddr from);
void openrac_ui_state_followed(gaddr to);
void openrac_ui_state_catch_up(gaddr to);

/* The game starts a new display list at `from`: a draw takes all that was sent in it up to the draw's
 * place (catch_up). For a game whose programs each have their own routines for the settings, where
 * this one call follows them all. `swapped`: the game builds its two lists in turn and this one is
 * the other's place. What was followed of the list built there before is then cleared: the game
 * leaves packets empty, to fill them later, and they would hold that list's. */
void openrac_ui_state_list(gaddr from, int swapped);

/* Defines the wrapper of `name`, a routine of the game called with `arguments` that sends settings:
 * the game's own, `original`, runs, and what it sent between the places of the list's cursor
 * `cursor` is taken. */
#define OPENRAC_SETTINGS_ROUTINE(cursor, name, original, parameters, arguments)                    \
    void name parameters {                                                                         \
        const gaddr before = GREF(gaddr, cursor);                                                  \
                                                                                                   \
        original arguments;                                                                        \
        openrac_ui_state_sent(before, GREF(gaddr, cursor));                                        \
    }

/* The sides of the games' text window: 512 pixels in 16ths. They leave out a glyph past it. */
#define OPENRAC_UI_WINDOW_LOW 0x7000
#define OPENRAC_UI_WINDOW_HIGH 0x9000

/* The port's own text may stand `side` pixels beside the game's screen, in a wide picture's margins,
 * until this is called again with 0. */
void openrac_ui_room(float side);

/* Whether the glyph at `corners` (left, top, right, bottom, in 16ths) is past the window, whose left
 * or right side goes out with a line moved by `moved`, and both with the room above. */
int openrac_ui_glyph_outside(const int corners[4], int moved);

/* The state the 2D layer is drawn with now. */
const openrac_ui_state* openrac_ui_state_now(void);

#ifdef __cplusplus
}
#endif

#endif
