/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Remote players play what they sent at the pace of their connection (mp_timeline.h). */
#ifndef OPENRAC_RAC3_MP_PLAYBACK_H
#define OPENRAC_RAC3_MP_PLAYBACK_H

#include <stddef.h>
#include <stdint.h>

#include "openrac/guest.h"

/* Runs one frame of the remote player `player`: `game` is the player's update and `apply_pad` the
 * game's own reading of the last report into the player's stand-in pad. */
void rac3_mp_playback_update(int map, gaddr player, void (*game)(gaddr), void (*apply_pad)(gaddr));

/* Around the game's reading of a report in that update, which is just before the player moves. */
void rac3_mp_playback_pad(gaddr player, void (*game)(gaddr));

/* Around the update of the local player `player`, which sends its movement. `removed` is the input
 * delay in ticks the game would have, or 0 when it still has it. */
void rac3_mp_playback_own_begin(gaddr player, int removed);
void rac3_mp_playback_own_end(void);

/* A movement packet of the local player goes out: gives it the place that fits its input. */
void rac3_mp_playback_own_send(uint8_t* packet, size_t length);

/* Around the game's handling of a movement packet from `client`: joins it to its first part. */
void rac3_mp_playback_receive(int client, uint8_t* packet, size_t length);
void rac3_mp_playback_received(void);

#endif
