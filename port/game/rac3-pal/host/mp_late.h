/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Joining a match that already runs. The host opens its match, lets the newcomer in through the
 * game's own join handler and later sends it the match as it stands. The newcomer loads the map like
 * at any start, asks for the match and puts it into its own game (mp_world.h).
 *
 * See docs/MP_PROTOCOL.md, "Late joins". */
#ifndef OPENRAC_RAC3_MP_LATE_H
#define OPENRAC_RAC3_MP_LATE_H

#include <stddef.h>
#include <stdint.h>

#include "mp_net_internal.h"

/* A RELAY_WORLD message: u32 request number, u8 part, u8 parts, then at most this much in all. */
#define MP_LATE_HEADER 6
#define MP_LATE_PART 1024

/* Returns whether this console hosts a running match that takes new players now. */
int mp_late_open(void);

/* Prepares the game to take the join request `message` (class and channel first) of client `client`
 * into the running match, and picks the player's team in it. Returns 0 when there is no room.
 * After 1 the caller hands the request to the game and then calls mp_late_end. */
int mp_late_begin(uint8_t* message, size_t length, int client);

/* Puts back what mp_late_begin changed. The settings call it before they are sent, so nobody sees
 * the changed values. Does nothing a second time. */
void mp_late_end(void);

/* Returns whether member `m` of settings slot `slot`, whose hero is not here, is still loading a
 * match that runs. */
int mp_late_loading(int slot, const member* m);

/* The hero of late member `m` came into settings slot `slot`: it starts with no score. */
void mp_late_arrived(int slot, member* m);

/* Takes the first settings of a room. With `started` this console joins a running match. */
void mp_late_settings(int started);

/* Returns 1 while this console has joined a running match and is still in the menus, where the
 * match's own messages have no handler. */
int mp_late_outside(void);

/* Returns whether this console joined late and does not have the match yet. */
int mp_late_waiting(void);

/* Asks for the match, and puts it into the game once it is here. Runs once a network update. */
void mp_late_frame(void);

/* The host's side: answers request `number` (LE u32) of session `from` with the match. */
void mp_late_request(int32_t from, const uint8_t* number);

/* The newcomer's side: takes one part of the match. */
void mp_late_receive(const uint8_t* part, size_t length);

/* A match began or ended: forgets everything about the last one. */
void mp_late_reset(void);

#endif /* OPENRAC_RAC3_MP_LATE_H */
