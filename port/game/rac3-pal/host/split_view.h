/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* Two players' split screen (mp_maps.c): where each view lies in the picture, and where the game
 * and the port lay out the 2D drawn in it. The views share the whole picture, one above the other
 * or side by side (the setting game_split_screen). */
#pragma once

/* What is being drawn in a view. Each has a canvas of its own, whose middle is the view's. */
typedef enum Rac3SplitPart {
    /* What stands over the world (the reticles, the players' names): the view as it is. */
    RAC3_SPLIT_WORLD,
    /* The port's own panels: as wide as the game's view was, and as tall as the view. */
    RAC3_SPLIT_PANELS,
    /* The game's HUD: the size of the game's own view, its parts out at the view's edges. */
    RAC3_SPLIT_HUD
} Rac3SplitPart;

/* The canvas of the part being drawn. */
typedef struct Rac3SplitCanvas {
    /* Whose view it is: 0 the upper or the left one. */
    int player;
    /* The players' views stand side by side. */
    int beside;
    /* Its size in the game's 2D pixels, and how many pixels of the screen one of them takes. */
    float width, height, scale;
    /* How far the view goes on past it to each side, and above and below, in its own pixels. */
    float side, down;
    /* How much of it the match's HUD takes at the right edge, near the top. */
    float match;
    /* The view's middle on the screen. */
    float middle_x, middle_y;
    /* What the game cuts the whole view to: left, top, right and bottom, the last two past the last
     * pixel kept. It is not the port's view: it stops at the screen's sides. */
    float cut[4];
} Rac3SplitCanvas;

/* Takes the canvas of the view being drawn; returns 0 outside two players' views. */
int rac3_split_canvas(Rac3SplitCanvas* out);

/* What follows in the view is `part`. Does nothing outside two players' views. */
void rac3_split_part(Rac3SplitPart part);

/* Starts (1) and ends (0) the scoreboard in a player's view: in a tall view it goes under the
 * match's HUD at the right edge, whose place it reaches. Does nothing outside two players' views. */
void rac3_split_scoreboard(int on);

/* Whether two players' views have just been drawn and the match's own HUD, which the game draws
 * once over the whole screen, comes next. */
int rac3_split_over(void);

/* Puts that HUD at the right edge of `player`'s view; -1 when it has been drawn in both. */
void rac3_split_over_view(int player);

/* Starts (1) and ends (0) the match's clock in that view: it goes beside the radar. */
void rac3_split_over_timer(int on);
