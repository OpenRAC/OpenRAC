/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Going Commando: the Ship Shack's list for the mods (ship_shack.c). */
#ifndef OPENRAC_RAC2_SHIP_SHACK_H
#define OPENRAC_RAC2_SHIP_SHACK_H

#include <stdint.h>

/* openrac_api.vendor_paint_color_set and vendor_row_add (the play host's): 1 when taken, else 0. */
int rac2_ship_shack_color_set(int paint, uint32_t color);
int rac2_ship_shack_row_add(
    uint32_t mask, uint32_t value, int price, int skill_points, const char* name
);
/* The game's address of a mod's row's name, for the text lookup; 0 for an id that is none. */
uint32_t rac2_ship_shack_text(int id);

/* rac2-decomp's calls (hostgen namespaces them with game_): at the end of the list's build, before
 * the cursor moves (direction 1 or -1), and the colour of a row's icon (UINT32_MAX for none). */
void game_openrac_rac2_ship_list_built(unsigned state, int progress, unsigned bits);
void game_openrac_rac2_ship_list_step(unsigned state, int direction);
unsigned game_openrac_rac2_ship_row_color(unsigned row);

#endif
