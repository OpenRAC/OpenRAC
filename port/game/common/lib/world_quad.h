/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The quads a game's draw callbacks draw in the world (sparks, smoke, glints, shadows). Every game
 * has one routine for them, with one record: the host C that wraps it reads the record here and
 * hands the quad to the window, with the tests that hold where the game draws it (strip_state.h).
 */
#ifndef OPENRAC_LIB_WORLD_QUAD_H
#define OPENRAC_LIB_WORLD_QUAD_H

#include "openrac/game_host.h"
#include "strip_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A quad as the game asks for it. */
typedef struct openrac_world_quad {
    /* Its shape, colours and whose it is; openrac_world_quad_draw fills in the rest. */
    openrac_game_quad quad;
    /* The settings it is drawn with: its record's, and the tests the game set last. */
    openrac_strip_settings settings;
} openrac_world_quad;

/* Reads the quad record at `record` into `quad`, its corners through the matrix at `matrix` when
 * that is not 0. */
void openrac_world_quad_read(openrac_world_quad* quad, gaddr record, gaddr matrix);

/* Hands `quad` to the window. `found`: what an openrac_strip_image found for its texture word in
 * quad->quad.image. */
void openrac_world_quad_draw(openrac_world_quad* quad, int found);

#ifdef __cplusplus
}
#endif

#endif
