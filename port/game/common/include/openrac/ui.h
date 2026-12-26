/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The 2D layer every game shares (port/ui, docs/port/FRAME_RECORDER.md section 6): a game's
 * wrapped 2D routines hand it what they would draw, from the game's own data, and it records the
 * native quads (openrac/ui_item.h) through the frame recorder (openrac/frame.h). A game says where
 * its data is through its adapter; the core knows no game.
 */
#ifndef OPENRAC_UI_H
#define OPENRAC_UI_H

#include <stdint.h>

#include "openrac/ui_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a game tells the 2D layer. Fields a game does not have stay NULL. */
typedef struct openrac_ui_adapter {
    /* The screen the game draws its 2D in, in its pixels (512 x 448 on PAL): what 2D coordinates
     * span. NULL: 512 x 448. */
    void (*screen)(float* width, float* height);
    /* Page `page` of font `font` as the game keeps it: nonzero when there is one. */
    int (*font_page)(int font, int page, openrac_game_ui_image* out);
    /* Image `index` of the game's table `table` (its HUD bank, menu art, icons): nonzero when there
     * is one. */
    int (*image)(int table, int index, openrac_game_ui_image* out);
} openrac_ui_adapter;

/* The game's adapter, kept (not copied) from now on. */
void openrac_ui_set_adapter(const openrac_ui_adapter* adapter);

/* The game's 2D screen, as its adapter says (512 x 448 without one). A non-finite or nonpositive
 * dimension also takes its corresponding default, keeping native scaling usable during loading. */
void openrac_ui_screen(float* width, float* height);

/* A glyph of text: the cell `cell` (u0, v0, u1, v1, in the page's texels) of `page`, drawn over
 * `rect` (x0, y0, x1, y1, in the game's 2D pixels), each corner in its colour (`rgba`, strip order:
 * top left, top right, bottom left, bottom right; 0xAABBGGRR, 0x80 full). Drawn sharp at any size
 * from the page's distance field. Nonzero when the window draws it; 0: the caller draws its way. */
typedef struct openrac_ui_glyph {
    openrac_game_ui_image page;
    float cell[4];
    float rect[4];
    uint32_t rgba[4];
} openrac_ui_glyph;

int openrac_ui_draw_glyph(const openrac_ui_glyph* glyph);

/* A quad of an image, or of colour alone: four corners (strip order: 0-1-2, 1-2-3) in the game's
 * 2D pixels, each corner's texel of `image` and colour; `flags` OPENRAC_UI_FLAT (no image: the
 * colours alone), OPENRAC_UI_SHADED (shaded between the corners' colours, else each triangle in
 * the colour of its last corner), OPENRAC_UI_NEAREST (the image texel by texel), OPENRAC_UI_REPEAT
 * (the image repeated past its edges), OPENRAC_UI_MASK (its alpha alone, into the target's). Nonzero when the
 * window draws it; 0: the caller draws its way. */
typedef struct openrac_ui_quad {
    openrac_game_ui_image image;
    float x[4], y[4];
    float u[4], v[4];
    uint32_t rgba[4];
    uint32_t flags;
} openrac_ui_quad;

int openrac_ui_draw_quad(const openrac_ui_quad* quad);

/* An axis-aligned rectangle `rect` (x0, y0, x1, y1) of the texels `cell` (u0, v0, u1, v1) of
 * `image`, each corner in its colour (strip order), as openrac_ui_draw_quad. Without an image
 * (`image` NULL) it is drawn in its colours alone, as with OPENRAC_UI_FLAT. */
int openrac_ui_draw_rect(
    const openrac_game_ui_image* image,
    const float rect[4],
    const float cell[4],
    const uint32_t rgba[4],
    uint32_t flags
);

/* What the 2D layer draws from here on is cut to `rect` (x0, y0, x1, y1 in the game's 2D pixels,
 * x1 and y1 past the last pixel kept; NULL: the whole target), as the game's own scissor cuts it. */
void openrac_ui_scissor(const float* rect);

/* The HUD's placement: what the layer draws from openrac_ui_place_begin to openrac_ui_place_end is
 * the game's HUD, its elements (the items that overlap) whose middle lies past the middle third of
 * the screen moved `side` of the game's pixels out to their side (the player's "HUD: Edges" in a
 * wider picture: openrac_game_hud_side; 0 moves nothing). Carried on each item
 * (openrac_game_ui_item::side, ::place); nothing is written into the game's display list. A begin
 * inside a placement belongs to it. */
void openrac_ui_place_begin(int side);
void openrac_ui_place_end(void);
/* What the layer draws from openrac_ui_line_begin to openrac_ui_line_end is one line of text: in a
 * placement its words and icons, which do not overlap, stay together. A line begun inside another
 * belongs to it. */
void openrac_ui_line_begin(void);
void openrac_ui_line_end(void);
/* While `held` is nonzero, what a placement draws stays where the game put it, whatever it overlaps:
 * a part of the HUD that belongs in the picture's middle. */
void openrac_ui_place_hold(int held);
/* As openrac_ui_place_hold, but only across: the items still go up or down in a split-screen view
 * (openrac_ui_view). Elsewhere it holds them whole. */
void openrac_ui_place_hold_across(int held);

/* One view of a split screen, in the game's 2D pixels (both rectangles x0, y0, x1, y1).
 *
 * `rect` is what the view covers on the screen; it may reach past the screen's sides in a wider
 * picture. The game lays the view's 2D out in `canvas`, whose middle comes to `rect`'s middle: what
 * the layer draws is scaled by `scale` about it and cut to `rect`. Something that covers the whole
 * canvas covers the whole view. A scissor (openrac_ui_scissor) is the canvas's too. An
 * element of a placement (openrac_ui_place_begin, whatever its side) goes out `side` across and
 * `down` up or down, from the middle third of the canvas towards the view's edges. */
typedef struct openrac_ui_split_view {
    float rect[4];
    float canvas[4];
    float scale;
    float side;
    float down;
} openrac_ui_split_view;

/* What the layer draws from here on belongs to `view` (kept as it is now); NULL: to the whole
 * screen again. A scissor in effect ends. */
void openrac_ui_view(const openrac_ui_split_view* view);

/* Image `index` of the game's table `table`, through its adapter: nonzero when there is one. */
int openrac_ui_image(int table, int index, openrac_game_ui_image* out);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_UI_H */
