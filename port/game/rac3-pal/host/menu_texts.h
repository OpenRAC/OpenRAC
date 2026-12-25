/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * The texts Up Your Arsenal's font printed since the last take, the button icons in them and the
 * plain boxes drawn (ui2d.c records them as it draws), in the pixels of the game's 2D screen.
 * The keyboard and mouse points at menu items by them (rac3 keyboard_mouse).
 */
#ifndef OPENRAC_RAC3_MENU_TEXTS_H
#define OPENRAC_RAC3_MENU_TEXTS_H

#include "openrac/guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The most texts, button icons and boxes kept between two takes; more are left out. */
#define OPENRAC_RAC3_MENU_TEXTS_MAX 128
#define OPENRAC_RAC3_MENU_ICONS_MAX 32
#define OPENRAC_RAC3_MENU_BOXES_MAX 256

/* A text drawn: its box and whether a button icon is in it. */
typedef struct openrac_rac3_menu_text {
    float x0, y0, x1, y1;
    int has_icon;
} openrac_rac3_menu_text;

/* A button icon drawn: its glyph code (0x10 Cross to 0x17 R2) and the box from it to the next icon
 * or the text's end. */
typedef struct openrac_rac3_menu_icon {
    int code;
    float x0, y0, x1, y1;
} openrac_rac3_menu_icon;

/* An untextured box drawn: the bar behind a list's selected row, a slider's track, a panel. */
typedef struct openrac_rac3_menu_box {
    float x0, y0, x1, y1;
} openrac_rac3_menu_box;

/* The texts, the icons or the boxes drawn since the last take, into `out`. Returns how many. */
int openrac_rac3_take_menu_texts(openrac_rac3_menu_text* out);
int openrac_rac3_take_menu_icons(openrac_rac3_menu_icon* out);
int openrac_rac3_take_menu_boxes(openrac_rac3_menu_box* out);
/* The size, in pixels, of the screen those places are on. Returns 0 while level 39's menus are up:
 * they take the mouse themselves (mp_ui_pointer.c). */
int openrac_rac3_menu_screen(float* width, float* height);

/* Whether the player is on the keyboard and mouse with key icons: a page's tabs, which the game
 * prints as the letters "L1" to "R2", are then drawn as those buttons' icons, so they show the
 * player's keys. */
void openrac_rac3_menu_tab_icons(int on);

/* ui2d.c: a print of `text` starts (`length` characters, below 0 to its end), draws a glyph from
 * the cell (u, v) of its font at `rect` (left, top, right, bottom), and ends. */
void rac3_menu_text_begin(gaddr text, int length);
void rac3_menu_text_glyph(int u, int v, const float rect[4]);
void rac3_menu_text_end(void);
/* ui2d.c: an untextured box is drawn, its corners at (`x`, `y`). */
void rac3_menu_box(const float x[4], const float y[4]);

#ifdef __cplusplus
}
#endif

#endif
