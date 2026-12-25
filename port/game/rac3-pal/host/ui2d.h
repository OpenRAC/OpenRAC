/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/* What ui2d.c shares with the level's HUD (hud.c): whose copy of the 2D layer draws, and its
 * helpers. */
#pragma once

#include <stdint.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/ui.h"

/* A program's copy of the 2D layer: the word holding its display list's cursor, the words holding
 * its HUD texture tables (by a texture's number a 4-byte entry, whose halfword at +2 indexes the
 * 8-byte image entries, +6 and +7 the log2 sizes). */
typedef struct Rac3Ui2d {
    /* The word holding the display list's cursor. */
    gaddr cursor;
    /* The word holding the HUD texture entries' table, 4 bytes a texture. */
    gaddr hud_entries;
    /* The word holding the HUD image entries' table, 8 bytes an image. */
    gaddr hud_images;
} Rac3Ui2d;

/* The boot program's copy, which frontbin's globals are too. */
Rac3Ui2d rac3_ui2d_boot(void);
/* The loaded level's copy (Veldin's addresses, relocated to the level's). */
Rac3Ui2d rac3_ui2d_level(void);
/* Level 39's copy in the multiplayer executable, relocated to the map loaded (or level 39's own). */
Rac3Ui2d rac3_ui2d_mp_level(void);
/* A 2D position (12.4) on the chip's screen, with the game's offset. */
int rac3_ui2d_screen_x(int sixteenths);
/* Returns a y position (12.4) on the chip's screen, with the game's offset. */
int rac3_ui2d_screen_y(int sixteenths);
/* Moves what a map prints from here on `x` pixels right (the lines of a match's HUD go out to a wide
 * picture's side); 0 ends it. */
void rac3_ui2d_text_shift(float x);
/* A picture that slides slowly, from `left` and `width` wide in the game's 2D pixels: the game cuts
 * both to whole pixels, so it would move by a pixel at a time and change its width. Until a call
 * with a width of 0, the turned quad the game puts there is drawn at its own place. */
void rac3_ui2d_slide(float left, float width);
/* Draws `quad` through the shared 2D layer, in its place: the split screen's panels go out to the
 * sides of a wider picture (rac3_ui2d_split_panels). Every quad of rac3's 2D host code goes through
 * here. Returns what openrac_ui_draw_quad does. */
int rac3_ui2d_draw_quad(openrac_ui_quad* quad);
/* Whether what follows is the split screen's own frame, drawn over both views once the whole screen
 * is laid out again: the panel beside each view and the line between the views. In a picture wider
 * than the game's, the upper player's panel then goes to the picture's right edge, the lower one's
 * to its left edge, and the line reaches both. The views widen to meet them (mp_maps.c). */
void rac3_ui2d_split_panels(int on);
/* The HUD's screens follow, with a placement of their own (openrac_ui_place_begin). They draw the
 * panels' patterns too, as records of the older kind, which no placement moves: those still go out
 * with the panels until the next rac3_ui2d_split_panels. */
void rac3_ui2d_split_screens(void);
/* A HUD texture's size in texels. */
void rac3_ui2d_hud_size(const Rac3Ui2d* u, int tex, int* tw, int* th);
/* The game sets `reg` of its graphics chip to `value` on the level's list: a page that draws with
 * packets of its own (the pause menu's map) is drawn as it does. */
void rac3_ui2d_setting(int reg, uint64_t value);
