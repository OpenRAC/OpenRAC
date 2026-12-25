/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Custom maps in online play: the maps a server offers, the map of the player's room and who has it
 * already (docs/MP_PROTOCOL.md, "Custom maps"). Game thread only. mp_custom_map.c. */
#ifndef RAC3_MP_CUSTOM_MAP_H
#define RAC3_MP_CUSTOM_MAP_H

#include <stddef.h>
#include <stdint.h>

#include "mp_filters.h"
#include "openrac/guest.h"

/* The most maps a server offers at once. */
#define MP_CUSTOM_MAPS 64

/* A map name's or maker's longest text, its zero counted. */
#define MP_CUSTOM_NAME 32

/* A map the server offers. */
typedef struct {
    int number; /* the server's, from 1; 0 is a map of the disc */
    int base;   /* the disc's map it stands on, 40 to 49 */
    uint32_t size;
    uint8_t digest[32];
    char name[MP_CUSTOM_NAME], maker[MP_CUSTOM_NAME];
} mp_custom_map;

/* Returns how many maps the server offers, 0 when its option is off. */
int mp_custom_count(void);

/* Returns map `index` of the offer, or NULL. */
const mp_custom_map* mp_custom_at(int index);

/* Returns the offered map with `number`, or NULL. */
const mp_custom_map* mp_custom_by_number(int number);

/* Returns the number of the room's map, 0 for one of the disc. */
int mp_custom_room(void);

/* Returns the offered map of the room, or NULL for one of the disc. */
const mp_custom_map* mp_custom_room_map(void);

/* The next room this player makes plays map `number` (0: the disc's). */
void mp_custom_choose(int number);

/* Returns the percent (0 to 100) a member still loads the room's map with, RAC3_MAP_FAILED when it
 * failed, or -1 when the member has the map or the room needs none. */
int mp_custom_loading(int32_t session);

/* Returns whether this player has the room's map, and whether every member has. A room on a disc's
 * map needs none. */
int mp_custom_ready(void);
int mp_custom_all_ready(void);

/* Takes packet 32. A frame that is not as the protocol says closes nothing and changes nothing. */
struct mp_custom_frame {
    const uint8_t* bytes;
    size_t size;
};

void mp_custom_receive(struct mp_custom_frame frame);

/* Once per pump of the links: starts the download and tells the server about it. */
void mp_custom_tick(void);

/* The player left the room, or the server's link is new. */
void mp_custom_left(void);
void mp_custom_link_opened(void);

/* Reads a game list row's policy, and the number of its map where the server sends one. Returns the
 * bytes read, 0 for a damaged row. */
size_t mp_custom_listing(mp_listing* policy, const uint8_t* bytes, size_t size, int roles);

/* A level's program was loaded: the room's map goes over it, or the disc's level stays. */
void mp_custom_level(int overlay);

/* A map unpacked a WAD stream of `size` bytes: its gameplay data or its level data get the custom
 * map's changes. */
void mp_custom_unpacked(gaddr source, gaddr destination, int size);

#endif /* RAC3_MP_CUSTOM_MAP_H */
