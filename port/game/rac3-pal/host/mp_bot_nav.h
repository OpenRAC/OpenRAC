/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Where a bot can walk: a graph of floor cells found by rays through the loaded map's own
 * collision, so it holds for every map, a server's own too. It grows from the places players
 * stand, a few hundred rays a tick, and can be asked for a way while it grows. */
#ifndef OPENRAC_RAC3_MP_BOT_NAV_H
#define OPENRAC_RAC3_MP_BOT_NAV_H

#include <stdint.h>

/* What a step of a way needs besides walking. */
enum mp_nav_step {
    MP_NAV_WALK,
    MP_NAV_JUMP,
    MP_NAV_LEAP,    /* A jump on a jump pad, which throws the player far. */
    MP_NAV_TELEPORT /* A press on a teleporter. */
};

/* One place on a way. */
struct mp_nav_point {
    float at[3];
    enum mp_nav_step step; /* How to get here from the place before. */
    float pad[3];          /* Where to stand for it, with MP_NAV_LEAP and MP_NAV_TELEPORT. */
};

/* The longest way that is handed out; a longer one is cut and asked for again on the way. */
#define MP_NAV_POINTS 64

/* Forgets the graph: another map is loaded, or the match is over. */
void mp_nav_reset(void);

/* Grows the graph by one tick's rays. `place` is where a player stands now, from which it can grow
 * too. */
void mp_nav_grow(const float place[3]);

/* Returns 1 once no place is left to grow from. */
int mp_nav_grown(void);

/* Returns 1 when nothing solid is between the two places. */
int mp_nav_clear(const float from[3], const float to[3]);

/* Returns 1 when the way from `from` to `to` is open and a floor that does no harm is at most `fall`
 * under `to`. */
int mp_nav_step(const float from[3], const float to[3], float fall);

/* A pad of the map that takes a player elsewhere. */
struct mp_nav_link {
    float from[3], to[3];
    enum mp_nav_step step;
};

/* The most pads of a map. */
#define MP_NAV_LINKS 32

/* Tells the graph which pads the bot can use now, MP_NAV_LINKS at most. */
void mp_nav_links(const struct mp_nav_link* links, int count);

/* Finds the way from `from` to `to`, or to the known place nearest to it. Returns how many points
 * it wrote to `out` (MP_NAV_POINTS at most), 0 when `from` is not on the graph. */
int mp_nav_way(const float from[3], const float to[3], struct mp_nav_point* out);

/* Gives the ways a new taste: places cost a little more or less by `seed`, so another way of about
 * the same length is taken. */
void mp_nav_taste(uint32_t seed);

/* Makes the ground around `place` dearer to cross: a bot died or got stuck there. */
void mp_nav_avoid(const float place[3], float radius);

/* A turret that watches the ground around it. */
struct mp_nav_watcher {
    float at[3];
    float reach;
};

/* Makes the ground in reach of the `count` turrets dearer to cross, and all other ground as
 * before. */
void mp_nav_watch(const struct mp_nav_watcher* watchers, int count);

/* Writes a random place of the graph to `out`. Returns 0 while there is none. */
int mp_nav_random(unsigned number, float out[3]);

#endif /* OPENRAC_RAC3_MP_BOT_NAV_H */
