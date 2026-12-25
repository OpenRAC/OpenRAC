/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What a broken connection lost. TCP takes with it what was on the way, and nothing is sent until
 * the player is back, so a unit made meanwhile would stay unseen for the whole match. Both ends
 * count the PACKET_RELAY frames they send and receive. After a resume each says how many it got
 * and gets the rest again, except what is of no use later (movement, shots).
 *
 * Game thread only. */

#ifndef OPENRAC_RAC3_MP_REPLAY_H
#define OPENRAC_RAC3_MP_REPLAY_H

#include <stddef.h>
#include <stdint.h>

/* A new session: both counts start at 0. */
void mp_replay_reset(void);

/* The player left the room: its frames are of no use in the next one. */
void mp_replay_forget(void);

/* Notes a frame written for the server, from its packet id on. With `lost` the link is down: a
 * frame that matters later is kept for the resume. */
void mp_replay_sent(const uint8_t* frame, size_t length, int lost);

/* The frame with `newer` counted frames after it was taken out again before it was sent. */
void mp_replay_withdraw(unsigned newer);

/* Counts a frame from the server. */
void mp_replay_receive(void);

/* How many frames came from the server. */
uint32_t mp_replay_received(void);

/* Whether a room message on `channel` (-1 for another kind of frame) matters after a while. */
int mp_replay_lasting(int channel);

/* The server has `count` of the frames sent. The rest are handed to `send`, oldest first. */
void mp_replay_resend(uint32_t count, void (*send)(const uint8_t* frame, size_t length));

#endif
