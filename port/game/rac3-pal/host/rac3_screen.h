/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The screen glow and the second screen effect as native post passes (screen.c,
 * docs/port/SCREEN_EFFECTS.md): the host C of each copy's rows calls these with the copy's own
 * globals, relocated to the program loaded now. */
#ifndef RAC3_SCREEN_H
#define RAC3_SCREEN_H

#include <stdint.h>

#include "openrac/guest.h"

/* The glow's globals in one program: `word` the word the glow sets for the frame ($gp - 0xC0C in
 * the single-player levels; the tint's four words, the add-back weight follow it), `twice` the
 * byte that blurs the largest copy once more, `list` the display list's write pointer. */
typedef struct Rac3Glow {
    /* The word the glow sets for the frame. */
    gaddr word;
    /* The byte that blurs the largest copy once more. */
    gaddr twice;
    /* The display list's write pointer. */
    gaddr list;
} Rac3Glow;

/* The glow's first half: the word set and the whole glow recorded at the list's place. */
int rac3_screen_glow(const Rac3Glow* glow);
/* The glow's second half: the word cleared (the add-back is part of the recorded pass). */
int rac3_screen_glow_end(const Rac3Glow* glow);
/* The second effect: the frame blurred and mixed back with the distance, at the list's place;
 * `view` is the program's view context, whose near and far planes the game's depth is made from. */
int rac3_screen_soften(gaddr list, gaddr view);

/* How many times wider than the game's the view being drawn is: the picture's own share
 * (openrac_game_picture_wider), and more for one of two players' views, which is given the whole
 * width the picture gained (mp_maps.c, widen_view). The view tests and the sea's grid open by it. */
float rac3_view_wider(void);
/* The left and right side of the view being drawn as the window shows it, in the whole screen's 2D
 * pixels: past the game's screen in a wider picture (mp_maps.c). */
void rac3_view_sides(float* left, float* right);

#endif
