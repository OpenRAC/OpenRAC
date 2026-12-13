/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game's C symbols that program/control.cpp reads (openrac/game_host.h), for the
 * control_protocol test: a game of three levels with no play table until the test sets one.
 */

#include <stddef.h>

#include "openrac/game_host.h"

/* The game the ready line names. */
const openrac_game_info openrac_game =
    {"rac1-pal", "Ratchet & Clank (PAL)", "rac1", "SCES_000.00", 50, NULL, 60};

/* Three levels, named so that a level's name in a status line shows which one it is. */
static const char* const level_names[] = {"zero", "one", "two"};

/* The front end the level checks read. */
static const openrac_front_end front_end = {.levels = 3, .level_names = level_names};

/* What program/control.cpp reads the front end through. */
const openrac_front_end* openrac_game_front_end = &front_end;

/* No named map runs. */
const struct openrac_map_config* openrac_game_map = NULL;

/* The test sets its own play table. */
const openrac_game_play* openrac_game_play_host = NULL;

/* The developer tools, which only the windowed build reads. */
const openrac_game_tools* openrac_game_tools_host = NULL;
