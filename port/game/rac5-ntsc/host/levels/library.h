/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the wrapped functions of Size Matters' graphics library do besides running the game's own. The executable has
 * the library, and every module has a copy: draw_state.c wraps the first, library_modules.c the others. */
#ifndef RAC5_LIBRARY_H
#define RAC5_LIBRARY_H

#include <stdint.h>

#include "openrac/guest.h"

/* The display list in use (db_dlist). */
#define RAC5_CURRENT_LIST 0x01F78BC4u

/* ---- draw_state.c: keeps what the game sets ---- */

/* The matrix that the game loads for `slot` (PS2_MATRIX_SLOT). */
void rac5_take_matrix(int slot, gaddr matrix);

/* The vertex program that comes next: which kind of mesh it draws. */
void rac5_take_program(int program);

void rac5_take_alpha_test(int on, int reference, unsigned int compare);
void rac5_take_depth_test(int on, int compare);
void rac5_take_depth_write(int on);

/* The texture that is drawn with from here on: a GIM picture, or one that the game drew itself. */
void rac5_take_texture(gaddr image);
void rac5_take_drawn_texture(void);

/* ---- draw_2d.c: draws in the game's own 2D coordinates ---- */

/* The game's vertex program for flat things in 2D. */
#define RAC5_PROGRAM_2D 0

/* A rectangle of the texture from texel `s0`, `t0` to `s1`, `t1`. The colour is the game's: 0xFF is full. */
void rac5_draw_textured_rect(
    int x,
    int y,
    int width,
    int height,
    const float texels[4],
    uint32_t colour,
    uint32_t depth,
    int blended
);

/* The same, turned around its middle by `angle`, with a colour for each corner. */
void rac5_draw_turned_rect(
    int x,
    int y,
    int width,
    int height,
    const float texels[4],
    float angle,
    const uint32_t colours[4],
    uint32_t depth,
    int blended
);

/* A rectangle in one colour. */
void rac5_draw_flat_rect(
    int x, int y, int width, int height, uint32_t colour, uint32_t depth, int blended
);

/* A strip of `count` points of three numbers, one every `bytes` from `points`, in one colour, or each in the colour
 * that comes `bytes` after the last from `colours` (0: `colour` for all). `smooth_edges`: the game's switch for them. */
void rac5_draw_run(
    gaddr points,
    gaddr colours,
    uint32_t bytes,
    uint32_t count,
    uint32_t colour,
    uint32_t depth,
    int smooth_edges
);

#endif /* RAC5_LIBRARY_H */
