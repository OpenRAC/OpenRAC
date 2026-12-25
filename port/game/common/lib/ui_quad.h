/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */

/*
 * The 2D layer's quads drawn natively, what every game's wrapped draw routines share (rac1/host/
 * ui2d.c, rac2/host/ui2d.c): a quad goes to the window as a record (openrac_frame_ui_quad) with
 * the corners and texel coordinates its packet would have held, placed where the list has got to.
 */
#pragma once

#include <math.h>
#include <stdint.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "ui_state.h"
#include "ui_textures.h"

/* The quad to the window through the frame recorder (openrac/frame.h), drawn with the state the game
 * has set (ui_state.h), placed where the display list whose cursor is the word at `cursor` has got
 * to: nothing is written into the list. False when the 2D layer is replayed, and the caller sends
 * the game's own packet. */
static inline int openrac_ui_record(const openrac_game_ui_rect* q, gaddr cursor) {
    openrac_game_ui_rect drawn = *q;

    /* A quad's own wrap holds for what follows too, as in its packet. */
    if ((q->flags & 16u) != 0) {
        openrac_ui_state_set(8, q->clamp);
    }

    openrac_ui_textures_record(cursor);
    drawn.state = *openrac_ui_state_now();
    openrac_frame_anchor_at(cursor);
    return openrac_frame_ui_quad(&drawn);
}

/* An axis-aligned quad, (x0, y0) to (x1, y1) on the screen (12.4, offset as the game sends them)
 * and (u0, v0) to (u1, v1) in the texture (12.4), as a strip. */
static inline void openrac_ui_rect(
    openrac_game_ui_rect* q, int x0, int y0, int x1, int y1, int u0, int v0, int u1, int v1
) {
    q->x[0] = (uint32_t)x0, q->y[0] = (uint32_t)y0, q->u[0] = (uint32_t)u0, q->v[0] = (uint32_t)v0;
    q->x[1] = (uint32_t)x1, q->y[1] = (uint32_t)y0, q->u[1] = (uint32_t)u1, q->v[1] = (uint32_t)v0;
    q->x[2] = (uint32_t)x0, q->y[2] = (uint32_t)y1, q->u[2] = (uint32_t)u0, q->v[2] = (uint32_t)v1;
    q->x[3] = (uint32_t)x1, q->y[3] = (uint32_t)y1, q->u[3] = (uint32_t)u1, q->v[3] = (uint32_t)v1;
}

/* A line from (x0, y0) to (x1, y1) (12.4, offset as the game sends them), as a strip one pixel
 * wide. */
static inline void openrac_ui_line(openrac_game_ui_rect* q, int x0, int y0, int x1, int y1) {
    const float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    const float length = sqrtf(dx * dx + dy * dy);
    /* Half a pixel across the line; a line of no length is a pixel wide all the same. */
    const int across_x = length > 0.0f ? (int)lroundf(-dy / length * 8.0f) : 8;
    const int across_y = length > 0.0f ? (int)lroundf(dx / length * 8.0f) : 0;

    q->x[0] = (uint32_t)(x0 + across_x), q->y[0] = (uint32_t)(y0 + across_y);
    q->x[1] = (uint32_t)(x0 - across_x), q->y[1] = (uint32_t)(y0 - across_y);
    q->x[2] = (uint32_t)(x1 + across_x), q->y[2] = (uint32_t)(y1 + across_y);
    q->x[3] = (uint32_t)(x1 - across_x), q->y[3] = (uint32_t)(y1 - across_y);
}
