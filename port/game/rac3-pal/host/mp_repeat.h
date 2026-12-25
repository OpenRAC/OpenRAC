/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Repeated movement over secure UDP. Each movement packet carries input no other packet has, so a
 * datagram also holds every older packet the server has not confirmed (EXT_STATE_REPEAT). Copies of
 * shots, hits and the like travel the same way, so that a lost TCP segment does not hold them up.
 *
 * Game thread only. */

#ifndef OPENRAC_RAC3_MP_REPEAT_H
#define OPENRAC_RAC3_MP_REPEAT_H

#include <stddef.h>
#include <stdint.h>

/* Stamp (12 bytes), relay kind, flags and the game's largest movement packet with its prefix. */
#define STATE_SAMPLE_MAX (14 + 2 + 511)

/* "Everything of `source` up to this packet has arrived." Source 0 is the reader itself. */
struct state_ack {
    uint32_t source, generation, sequence;
};

/* Forgets the unconfirmed packets: a new match, or a new connection. */
void mp_repeat_reset(void);

/* Keeps a stamped packet of `length` bytes until it is confirmed or too old at `now` (ms). It takes the
 * place of earlier parts of the same movement packet. */
void mp_repeat_add(const uint8_t* sample, size_t length, int64_t now);

/* Writes the acks and the unconfirmed packets, oldest first, into `out`. Returns the bytes used. */
size_t mp_repeat_pack(
    const struct state_ack* acks, int count, uint8_t* out, size_t capacity, int64_t now
);

/* Whether no ack has moved on for a while. The UDP path may be gone then, which its probes notice
 * only after two seconds, so the packets should go over TCP too. */
int mp_repeat_unanswered(int64_t now);

/* Whether answers came much later than usual a moment ago, so the line should get fewer packets. */
int mp_repeat_crowded(int64_t now);

/* Finds the oldest movement TCP has not had. Returns its bytes, or 0 when TCP has it all. Copies of
 * events are passed over, as the events go over TCP anyway. It stays
 * for the next bundle: when UDP is back, that overtakes what TCP still holds up. */
size_t mp_repeat_take(const uint8_t** sample);

/* The server has this packet of ours and all before it. */
void mp_repeat_confirm(uint32_t generation, uint32_t sequence, int64_t now);

/* Whether a movement datagram holds a bundle. A single packet starts with a generation, never 0. */
int mp_repeat_is_bundle(const uint8_t* body, size_t length);

/* Checks a whole bundle and applies its acks. Returns the offset of its first packet, or 0. */
size_t mp_repeat_open(const uint8_t* body, size_t length, int64_t now);

/* Reads the packet at `*offset` of a checked bundle and moves on. Returns its bytes, or 0. */
size_t mp_repeat_next(const uint8_t* body, size_t length, size_t* offset, const uint8_t** sample);

#endif
