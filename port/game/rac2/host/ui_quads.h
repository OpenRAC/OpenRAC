/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/*
 * The 2D quads and GUI sprite elements Going Commando drew in its last whole frame, apart from
 * text, and the button icons in its text (ui2d.c records them as they go out): each quad's box in
 * the game's screen (512 x 416), a sprite element's centre (a box of no size), texture and colour.
 * The keyboard and mouse follows a grid's selection frame by the sprites (rac2 keyboard_mouse).
 */
#ifndef OPENRAC_RAC2_UI_QUADS_H
#define OPENRAC_RAC2_UI_QUADS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The most quads and sprite elements kept for one frame; later ones are dropped. */
#define OPENRAC_RAC2_UI_QUADS_MAX 256

/* One quad or GUI sprite element of the last whole frame, as the keyboard and mouse reads it. */
typedef struct openrac_rac2_ui_quad {
    float x0, y0, x1, y1; /* The box in the game's screen pixels (512 x 416). */
    uint64_t tex0;        /* the texture (TEX0; a sprite's shape), 0 for a flat colour */
    uint32_t colour;      /* ABGR, alpha 0x80 full */
    uint32_t element;     /* a GUI sprite element (its guest address), 0 for a quad */
    float frame;          /* a sprite element's shape frame (the Quick Select ring's slot) */
} openrac_rac2_ui_quad;

/* The most button icon spots kept for one frame; later ones are dropped. */
#define OPENRAC_RAC2_PROMPT_SPOTS_MAX 32

/* A button icon drawn in a text, with the rest of its line after it up to the next icon: where a
 * click presses that button. */
typedef struct openrac_rac2_prompt_spot {
    int cell;             /* the icon's cell along the font's row 96 (key_prompts.h) */
    float x0, y0, x1, y1; /* The icon and its line after it, in the game's screen pixels. */
} openrac_rac2_prompt_spot;

/* The last whole frame's button icon spots into out (at most OPENRAC_RAC2_PROMPT_SPOTS_MAX). */
int openrac_rac2_take_prompt_spots(openrac_rac2_prompt_spot* out);

/* Text wrapped in a box goes out between these (font.c), in the font of the glyph table (a
 * guest address): its glyphs' button icons are spots too. */
void openrac_rac2_box_text_begin(uint32_t table);
void openrac_rac2_box_text_end(void);

/* The last whole frame's quads into out (at most OPENRAC_RAC2_UI_QUADS_MAX): how many. */
int openrac_rac2_take_ui_quads(openrac_rac2_ui_quad* out);

/* A tick of the keyboard and mouse, before it looks: with no frame started since the last one
 * (a frame with no set-up), what was drawn since stands for the last whole frame. */
void openrac_rac2_ui_quads_tick(void);

/* The game's screen in pixels (g_screen_extent), left as they are when it holds none. */
void openrac_rac2_screen_size(float* width, float* height);

/* The map shown since the last call (map_markers.c), its box in the screen as fractions of it
 * (x0, y0, x1, y1): 1, or 0 for none. */
int openrac_rac2_take_map(float box[4]);

/* The mouse on the map shown: dragged by (dx, dy) of the screen (fractions of it), the map
 * following it, and zoomed by `notches` of the wheel (in for more), within the game's bounds. */
void openrac_rac2_map_move(float dx, float dy, float notches);

/* A frame starts (picture.c, the frame's set-up): the quads and spots drawn so far are the last
 * frame's. */
void openrac_rac2_ui_quads_frame(void);

#ifdef __cplusplus
}
#endif

#endif
