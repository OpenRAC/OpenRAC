/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game's C symbols that program/options.cpp reads and sets (openrac/game_host.h), for the
 * program_options test: rac1's PAL disc, and the start globals main.cpp defines in a program.
 */

#include <stddef.h>

#include "openrac/game_host.h"

/* The game the program's name, version and default paths come from. */
const openrac_game_info openrac_game =
    {"rac1-pal", "Ratchet & Clank (PAL)", "rac1", "SCES_509.16", 50, NULL, 60};

/* The start globals, as main.cpp starts them. */
int openrac_game_no_card = 0;
int openrac_game_start_level = -1;
int openrac_game_direct_start = 0;
