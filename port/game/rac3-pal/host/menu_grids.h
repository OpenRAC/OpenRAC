/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * Up Your Arsenal: single player's menus whose items are pictures, for the mouse: the pause menu's
 * weapons, gadgets, Quick Select and items pages, and the vendors' lists. The game is only read.
 */
#ifndef OPENRAC_RAC3_MENU_GRIDS_H
#define OPENRAC_RAC3_MENU_GRIDS_H

#ifdef __cplusplus
extern "C" {
#endif

/* The most items a grid has (a vendor's list), and the most grids up at once (the Quick Select page
 * has its items and its ring). */
#define OPENRAC_RAC3_GRID_CELLS_MAX 96
#define OPENRAC_RAC3_GRIDS_MAX 2

/* Which grid it is, so how the pad moves in it. */
typedef enum openrac_rac3_grid_kind {
    OPENRAC_RAC3_GRID_WEAPONS = 0, /* two rows of ten */
    OPENRAC_RAC3_GRID_GADGETS = 1, /* a row of five over a row of four */
    OPENRAC_RAC3_GRID_QUICK = 2,   /* four rows of five weapons, then two rows of four gadgets */
    OPENRAC_RAC3_GRID_ITEMS = 3,   /* two rows of five */
    OPENRAC_RAC3_GRID_RING = 4,    /* the Quick Select's eight slots, turned by L1 and R1 */
    OPENRAC_RAC3_GRID_STRIP = 5,   /* a vendor's strip, which scrolls under its middle */
    OPENRAC_RAC3_GRID_SKINS = 6    /* the skins, a list that scrolls under its middle row */
} openrac_rac3_grid_kind;

/* An item's box in pixels of the game's screen; a box of no width is out of sight. */
typedef struct openrac_rac3_grid_cell {
    float x0, y0, x1, y1;
} openrac_rac3_grid_cell;

/* A grid on the screen: its items, the selected one, and whether it takes a step now. */
typedef struct openrac_rac3_menu_grid {
    openrac_rac3_grid_kind kind;
    int count;
    int selected;
    int ready;
    openrac_rac3_grid_cell cells[OPENRAC_RAC3_GRID_CELLS_MAX];
} openrac_rac3_menu_grid;

/* The grids up now, into `out` (room for OPENRAC_RAC3_GRIDS_MAX). Returns how many. */
int openrac_rac3_menu_grids(openrac_rac3_menu_grid* out);

#ifdef __cplusplus
}
#endif

#endif
