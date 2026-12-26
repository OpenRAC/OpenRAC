/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A running match as bytes: scores, clock, nodes, turrets, flags, pickups, vehicles and AI units.
 * The host writes it for a player who joined late (mp_late.h), and that player's console applies it,
 * where it can through the game's own event handlers, so the game reaches the state by its own code.
 *
 * The bytes are records: u8 type, u8 length, then the fields, little endian. A reader skips a type
 * it does not know. See docs/MP_PROTOCOL.md, "Late joins". */
#ifndef OPENRAC_RAC3_MP_WORLD_H
#define OPENRAC_RAC3_MP_WORLD_H

#include <stddef.h>
#include <stdint.h>

/* Writes the match into `out`. Returns the bytes, 0 when they do not fit `capacity` or no match
 * runs. */
size_t mp_world_write(uint8_t* out, size_t capacity);

/* Puts a match into this console's game. Records that are cut short or name what this map does not
 * have are left out. */
void mp_world_apply(const uint8_t* data, size_t length);

/* Places the AI units of the last mp_world_apply, which the game makes a few frames later. */
void mp_world_settle(void);

/* Keeps this console from deciding for any object until it has the match. */
void mp_world_hold(void);

/* Remembers a room packet that later players need: how the AI units, their groups and the linked
 * objects were made. Every console keeps them, as any can become the host. */
void mp_world_note(const uint8_t* message, size_t length);

/* A match began or ended: forgets the packets. */
void mp_world_reset(void);

#endif /* OPENRAC_RAC3_MP_WORLD_H */
