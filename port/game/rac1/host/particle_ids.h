/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ratchet & Clank: what each particle is from one tick to the next, for the window to move it in
 * the frames between ticks (openrac_game_particle's `id`).
 *
 * The game reuses a freed record at once, often in the same tick, so a record's slot does not say
 * which particle it holds. Each particle gets a number when it is made instead, and keeps it until
 * it dies.
 *
 * A few types are made again each tick and drawn once: the halos of pickups, for one. Their id
 * comes from the moby that makes them, their type and their place among those it made that tick.
 *
 * It is all the port's own state, on the game's thread: game memory is only read.
 */
#ifndef OPENRAC_RAC1_PARTICLE_IDS_H
#define OPENRAC_RAC1_PARTICLE_IDS_H

#include <stdint.h>

/* The records of the particle pool (seen in game code: create_part, func_L00_00268760). */
#define RAC1_PARTICLES 2048u

/* The bytes of a particle's record (seen in game code: func_L00_00268760). */
#define RAC1_PARTICLE_BYTES 0x40u

/* Notes that the game made a particle in record `slot` while it updated the moby at `maker` (0 for
 * none). A slot past the pool is left out. */
void rac1_particle_made(uint32_t slot, uint32_t maker);

/* Gives the particles made since the last call that are drawn this tick only the ids of those made
 * in their place last tick. `records` is the pool, as it is when its particles are drawn. */
void rac1_match_remade_particles(const uint8_t* records);

/* Returns the id of the particle in record `slot` of the pool, never 0: the same in each tick it
 * lives, or for one made again each tick, the same as the last tick's. */
uint32_t rac1_particle_id(uint32_t slot);

#endif
