/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online front end (mpui/front/contract.h) for a game's binding: the contract itself, and what
 * the front end draws with, the game's fonts and pictures. The drawing goes through the native 2D
 * layer (openrac/ui.h). */
#ifndef OPENRAC_MP_FRONT_H
#define OPENRAC_MP_FRONT_H

#include <stdint.h>

#include "mpui/front/contract.h"
#include "openrac/ui_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One character of a font, in the font's own pixels. */
typedef struct openrac_front_glyph {
    int page;         /* the font's page it is on */
    float u, v, w, h; /* its cell there */
    float bearing;    /* how far its cell starts before the pen */
    float rise;       /* how far its cell starts under the line's top */
    float advance;    /* from its cell's left to the next pen place */
} openrac_front_glyph;

/* A shape of the game's menus, a frame's plate or a panel, in one of its poses. */
#define OPENRAC_FRONT_CORNERS 128
#define OPENRAC_FRONT_QUADS 64

typedef struct openrac_front_shape {
    int corners;
    int quads;
    /* Each corner from the shape's middle, in shares of the 4:3 picture, down and right. */
    float x[OPENRAC_FRONT_CORNERS], y[OPENRAC_FRONT_CORNERS];
    float u[OPENRAC_FRONT_CORNERS], v[OPENRAC_FRONT_CORNERS]; /* in the image's pixels */
    uint8_t quad[OPENRAC_FRONT_QUADS][4]; /* each quad's corners, in strip order */
    int textured;                         /* 0: the image is not used */
    openrac_game_ui_image image;
} openrac_front_shape;

/* What a game gives the front end. Font 0 has the wide capitals, font 1 the plain text. */
typedef struct openrac_front_host {
    /* The character `code` (Unicode) of `font`. Returns 0 when the font does not have it. */
    int (*glyph)(int font, uint32_t code, openrac_front_glyph* out);
    /* How much further right `next` goes after `code`, in the font's pixels. */
    float (*kerning)(int font, uint32_t code, uint32_t next);
    /* A page of a font. Returns 0 while it is not loaded. */
    int (*page)(int font, int page, openrac_game_ui_image* out);
    /* A picture the state names (openrac_front_state::map_picture). Returns 0 when it is not
     * there. */
    int (*picture)(int id, openrac_game_ui_image* out);
    /* The menus' own shape `id` in the pose `pose`. Returns 0 while it is not loaded. */
    int (*shape)(int id, float pose, openrac_front_shape* out);
    /* Lets what is drawn next reach the sides of a window wider than the game's picture. */
    void (*spread)(int on);
} openrac_front_host;

/* Keeps `host` (not copied) for every openrac_front_frame() from now on. */
void openrac_front_install(const openrac_front_host* host);

/* Forgets the fonts' measures and the images handed to the 2D layer, when the game has loaded
 * another program over the one they were for. */
void openrac_front_program_changed(void);

/* The part of the image room left for a binding's pictures (see openrac_front_hand_over). Returns
 * its address and sets `*bytes` to its size. */
uint32_t openrac_front_image_room(uint32_t* bytes);

/* Gives the 2D layer `data` as the image bytes at `at`, a place in openrac_front_image_room(). The
 * game's own memory there stays as it is. */
void openrac_front_hand_over(uint32_t at, const void* data, uint32_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_MP_FRONT_H */
