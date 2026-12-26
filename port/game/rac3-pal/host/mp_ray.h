/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Rays through the loaded map's collision that leave no trace in the game: everything the game's
 * own line query writes is put back. For the port's markers and the bots, between two of the
 * game's own queries. */
#ifndef OPENRAC_RAC3_MP_RAY_H
#define OPENRAC_RAC3_MP_RAY_H

#include <stdint.h>

#include "rac3_coll_line.h"

/* Keeps what the map's query `line` writes, before the first of any number of rays. Returns 0 when
 * no map is loaded; then no ray may be cast. */
int mp_ray_begin(rac3_coll_line_fn line);

/* Casts a ray between two places inside the map's cube (0 to 1,024 on each axis), past the moby at
 * the game's address `skip`. Returns 1 and writes the place it met to `hit` when something solid
 * is between. */
int mp_ray_cast(const float from[3], const float to[3], int skip, float hit[3]);

/* Returns what the last ray that met something met: the map's material number, 0 to 31. */
int mp_ray_material(void);

/* Returns a number made of the loaded map's collision: the same for the same map, another one for
 * every other map, the players' own maps included. */
uint64_t mp_ray_map_mark(void);

/* Puts back what was kept. */
void mp_ray_end(void);

#endif /* OPENRAC_RAC3_MP_RAY_H */
