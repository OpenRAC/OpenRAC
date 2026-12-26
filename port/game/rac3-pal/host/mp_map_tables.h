/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Where each multiplayer map keeps its lists of objects: the AI units, the network objects of the
 * level's mobys, the vehicles, and the mobys themselves. Every map is its own program with its own
 * addresses, so each has a row for the disc the port is built for. */
#ifndef OPENRAC_RAC3_MP_MAP_TABLES_H
#define OPENRAC_RAC3_MP_MAP_TABLES_H

#include "openrac/guest.h"

/* The bytes of one moby (seen in game code: func_L39_006779A8). */
#define MP_MOBY_BYTES 0x100u

/* One map's addresses in the game's memory. */
struct mp_map_tables {
    int map;        /* The map's overlay number. */
    gaddr units;    /* The unit table. */
    gaddr lists;    /* The heads of the used network objects, one list a type. */
    gaddr vehicles; /* The vehicle table. */
    gaddr vcount;   /* The word that counts the vehicles. */
};

/* Returns the row of overlay `map`, or NULL for one that has none. */
const struct mp_map_tables* mp_map_tables_of(int map);

/* Returns the address of moby `index` of overlay `map`, or 0 when the map has no such moby. With
 * `cls` not 0 the moby must also be of that class. */
gaddr mp_map_moby(int map, unsigned index, int cls);

/* Returns the index of the moby at `moby` in overlay `map`, or -1 for a moby outside its table. */
int mp_map_moby_index(int map, gaddr moby);

#endif /* OPENRAC_RAC3_MP_MAP_TABLES_H */
