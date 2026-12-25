/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The multiplayer probe (mp_probe.c): test-only lines in the log that say what this console sees of
 * every player and networked object, for the harness to compare across clients. */
#ifndef OPENRAC_RAC3_MP_PROBE_H
#define OPENRAC_RAC3_MP_PROBE_H

#include "openrac/guest.h"

/* Called once a frame (from the local player's update wrap in mp_fixes.c) with map `map` and the
 * local hero struct `player`. Does nothing unless OPENRAC_RAC3_MP_PROBE is set. */
void rac3_mp_probe_tick(int map, int player);

/* Called with every player's update and the map's functions that give and equip a weapon (a player's
 * gadget box, the weapon). For OPENRAC_RAC3_MP_PROBE_ARM and _DUEL. */
void rac3_mp_probe_arm(gaddr player, void (*give)(gaddr, int, int), int (*equip)(int, int));

/* Called with every player's update and the map's function that queues a hit for a moby. For
 * OPENRAC_RAC3_MP_PROBE_FLAGS. */
void rac3_mp_probe_flags(
    int map,
    gaddr player,
    void (*hurt)(gaddr moby, gaddr from, int flags, gaddr at, gaddr push, float damage)
);

/* Called with every update of a thrown mine. With OPENRAC_RAC3_MP_PROBE=SECONDS,corr it says where
 * this console's copy is. */
void rac3_mp_probe_mine(gaddr moby);

#endif
