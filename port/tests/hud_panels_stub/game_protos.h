/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The game functions the HUD panel test links against, in place of the generated prototypes. */
#pragma once
/* A guest address, as the generated header spells it. */
typedef unsigned int gaddr;
/* Draws the HUD panel of `element`; the host's wrapper under test. */
int game_FUN_L00_00239810(unsigned int element);
/* The game's own panel function the wrapper calls; the test stands in for it. */
int game_FUN_L00_00239810__game(gaddr element);
/* Returns the sprite frame of `frame` in the sprite group `group`. */
int game_FUN_001ff960(int group, int frame);
/* Draws sprite `frame` at (x, y), w by h, with `alpha`; declared, not called by the test. */
void game_FUN_001ffc30(int frame, int x, int y, int w, int h, int alpha);
/* The game's other sprite draw, with the same arguments; declared, not called by the test. */
void game_FUN_001ffe18(int frame, int x, int y, int w, int h, int alpha);
/* Returns the texture register value of sprite `frame`. */
unsigned long long game_FUN_001ffa10(int frame);
/* Draws a textured quad: the rectangle, its texture window, its colour and its texture. */
void game_FUN_001f5450(
    int x, int y, int w, int h, int u, int v, int uw, int vh, long long colour, long long texture
);
