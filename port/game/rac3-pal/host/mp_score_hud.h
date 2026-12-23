/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Copy the live scores into a page for the current view. No addresses cross the view boundary. */
#pragma once

#include "mpui/scoreboard.h"

typedef struct {
    mpui_score_page rows;
    int teams, flags;
    unsigned page, pages;
    char names[MPUI_PAGE_SIZE][17];
} MpBoard;

/* Return zero while the game has no board up or no players to display. */
int mp_score_read(int local, MpBoard* board);
