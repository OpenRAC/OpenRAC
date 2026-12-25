/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Direct hits between players on different consoles: the shooter's console says what it hit, the
 * target's console checks that and does the damage. */
#ifndef OPENRAC_RAC3_MP_HITS_H
#define OPENRAC_RAC3_MP_HITS_H

#include <stddef.h>
#include <stdint.h>

#include "openrac/guest.h"

/* The parts of the loaded map this needs. */
struct mp_hits_map {
    void (*queue)(gaddr moby, gaddr record);         /* the game's own damage queue */
    int (*attacker)(int player, int moby, int keep); /* fills the player's last attacker */
};

/* Damage of `source` is about to be queued for `moby`. Returns nonzero when the game shall go on
 * with it, or 0 when the shooter's console decides about it. */
int rac3_mp_hits_queue(const struct mp_hits_map* map, gaddr moby, gaddr record);

/* The same for a hit given in pieces: `push` is a vector. */
int rac3_mp_hits_add(
    const struct mp_hits_map* map, gaddr moby, gaddr source, int flags, gaddr push, float damage
);

/* Once a frame, before the player's update: remembers where a local player is and does the damage
 * of the claims that came for it. */
void rac3_mp_hits_update(const struct mp_hits_map* map, gaddr player);

/* The game has just filled the player's last attacker from `source`. */
void rac3_mp_hits_credit(gaddr player, gaddr source);

/* A claim from another console. Its form and its sender are checked already. */
void rac3_mp_hits_receive(const uint8_t* body, size_t length);

/* Whether a claim is well formed. The first two bytes are the target's slot and the shooter's. */
int rac3_mp_hits_valid(const uint8_t* body, size_t length);

/* Forgets everything: another match. */
void rac3_mp_hits_reset(void);

#endif
