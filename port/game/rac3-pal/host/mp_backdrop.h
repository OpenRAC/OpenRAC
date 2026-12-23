/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Camera flights for the online front end. Both releases use the same map coordinates. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Online maps in the order of the level table in play.c. */
enum {
    RAC3_BACKDROP_FIRST = 40,
    RAC3_BACKDROP_LAST = 49
};

/* Samples a map's flight from zero to one, in world units. Called on the game thread. */
void rac3_backdrop_camera(int level, float progress, float eye[3], float target[3]);

/* Draws the menus' background, after the flat picture and before the panels. `map_level` is the map
 * the screen shows, -1 for none: CREATE GAME and the staging room stay on it, the other screens
 * tour every map. */
void rac3_backdrop_draw(int map_level);

#ifdef __cplusplus
}
#endif
