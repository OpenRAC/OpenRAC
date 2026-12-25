/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The frames a broken connection may lose (mp_replay.h). */

#include "mp_replay.h"

#include <string.h>

#include "mp_net_internal.h"

#define REPLAY_FRAMES 1024
#define REPLAY_BYTES 0x20000u /* A minute of a busy match. */
#define NOT_SENT UINT32_MAX   /* Written while the link was down: after all that were sent. */
#define FRAME_KIND 5          /* After the packet id and the target. */

static struct {
    uint32_t sent, received;

    struct {
        uint32_t number;
        uint32_t length;
    } frame[REPLAY_FRAMES]; /* The oldest is first, here and in `bytes`. */

    unsigned count;
    size_t used;
    uint8_t bytes[REPLAY_BYTES];
} replay;

void mp_replay_reset(void) {
    replay.sent = replay.received = 0;
    mp_replay_forget();
}

void mp_replay_forget(void) {
    replay.count = 0;
    replay.used = 0;
}

int mp_replay_lasting(int channel) {
    switch (channel) {
        /* Movement and what goes with a moment of it: a late one would only surprise. */
        case CHANNEL_PLAYER_STATE_CHANGE:
        case CHANNEL_VEHICLE_UPDATE:
        case CHANNEL_PLAYER_STATE_STREAM:
        case CHANNEL_HIT_CLAIM:
        case CHANNEL_WEAPON_FIRE:
        case CHANNEL_KNOCKBACK:
        case CHANNEL_TALKING_FLAG:
            return 0;
        default:
            return 1;
    }
}

/* The game channel of a frame, or -1. The class and the channel follow the kind, and the flags. */
static int channel_of(const uint8_t* frame, size_t length) {
    if (length <= FRAME_KIND) {
        return -1;
    }

    const int kind = frame[FRAME_KIND];
    const size_t at = FRAME_KIND + (kind == RELAY_TYPED ? 2 : 1);

    if ((kind != RELAY_TYPED && kind != RELAY_ROOM_PACKET) || length < at + 2 || frame[at] != 2) {
        return -1;
    }

    return frame[at + 1];
}

/* Forgets the `n` oldest frames. */
static void forget_oldest(unsigned n) {
    size_t bytes = 0;

    for (unsigned i = 0; i < n; i++) {
        bytes += replay.frame[i].length;
    }

    replay.count -= n;
    replay.used -= bytes;
    memmove(replay.frame, replay.frame + n, replay.count * sizeof *replay.frame);
    memmove(replay.bytes, replay.bytes + bytes, replay.used);
}

void mp_replay_sent(const uint8_t* frame, size_t length, int lost) {
    if (!lost) {
        replay.sent++;
    }

    if (!mp_replay_lasting(channel_of(frame, length)) || length > REPLAY_BYTES / 4) {
        return;
    }

    /* A quarter goes at once, so that a full log is not moved for every frame. */
    while (replay.count == REPLAY_FRAMES || replay.used + length > REPLAY_BYTES) {
        forget_oldest((replay.count + 3) / 4);
    }

    replay.frame[replay.count].number = lost ? NOT_SENT : replay.sent;
    replay.frame[replay.count++].length = (uint32_t)length;
    memcpy(replay.bytes + replay.used, frame, length);
    replay.used += length;
}

void mp_replay_withdraw(unsigned newer) {
    const uint32_t number = replay.sent - newer;

    /* Only movement is ever withdrawn, and that is not kept. */
    for (unsigned i = replay.count; i > 0 && replay.frame[i - 1].number > number; i--) {
        if (replay.frame[i - 1].number != NOT_SENT) {
            replay.frame[i - 1].number--;
        }
    }

    replay.sent--;
}

void mp_replay_receive(void) {
    replay.received++;
}

uint32_t mp_replay_received(void) {
    return replay.received;
}

void mp_replay_resend(uint32_t count, void (*send)(const uint8_t* frame, size_t length)) {
    static uint8_t again[REPLAY_BYTES];
    static uint32_t lengths[REPLAY_FRAMES];
    unsigned first = 0;

    while (first < replay.count && replay.frame[first].number <= count) {
        first++;
    }

    forget_oldest(first);

    /* Sending notes each frame anew, with its new number. */
    const unsigned frames = replay.count;

    memcpy(again, replay.bytes, replay.used);

    for (unsigned i = 0; i < frames; i++) {
        lengths[i] = replay.frame[i].length;
    }

    mp_replay_forget();
    replay.sent = count;

    const uint8_t* next = again;

    for (unsigned i = 0; i < frames; i++) {
        send(next, lengths[i]);
        next += lengths[i];
    }
}
