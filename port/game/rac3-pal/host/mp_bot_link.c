/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bots' movement on their player's machine and in one stream to the server (mp_bot_link.h).
 *
 * On the machine a message goes through a pipe, which loses nothing: a bot tells its session and
 * one sample, the player's game sends each bot the same list of samples, every second tick.
 *
 * To the server a body looks like a bundle (mp_repeat.h) with BOT_BUNDLE for its number of acks:
 * then each sample with its length and its bot in front. The server answers each datagram with the
 * newest sample it has of every bot. A sample goes along three times, and again once its answer is
 * late, so two lost datagrams in a row cost nothing and a good line gets few repeats. */
#include "mp_bot_link.h"

#include <string.h>

#include "mp_bot.h"
#include "mp_net_internal.h"
#include "mp_repeat.h"
#include "openrac/game_copy.h"
#include "openrac/game_host.h"

/* The number of acks that says a body holds the movement of bots. */
#define BOT_BUNDLE 255
/* That body's zero and number of acks. */
#define BODY_HEADER 5
/* A sample's length and its bot, in such a body. */
#define BOT_HEADER 6
/* A sample's length and whom it is for, in a message to the bots. */
#define SHARE_HEADER 6
/* A session in front of what a bot tells. */
#define TELL_HEADER 4

/* Where a sample's third word, its channel and what a movement packet holds are. */
#define SAMPLE_WHO 8
#define SAMPLE_CHANNEL 15
#define SAMPLE_FLAGS 39
/* The flags of a packet that has not all its ticks yet (mp_playback.c). */
#define FLAGS_KIND 0x0C
#define FLAGS_PART 0x08

/* Every second tick, in milliseconds, with room for a tick that comes early. */
#define FLUSH_MS 30
/* Each sample goes along this many times, */
#define FIRST_SENDS 3
/* then again after this long without an answer, over TCP too after this long, */
#define RESEND_MS 120
#define TCP_MS 250
/* and after this long it is worth nothing. */
#define KEEP_MS 500
/* Half a second of the most bots, eight samples of each. */
#define WAITING (8 * MP_BOTS_MOST)

static struct {
    struct waiting_sample {
        int64_t since, sent_ms;
        int32_t bot;
        int sends, over_tcp;
        size_t length;
        uint8_t bytes[STATE_SAMPLE_MAX];
    } waiting[WAITING]; /* The oldest first. */

    int count;
    int64_t flush_ms;              /* The last flush. */
    int32_t session[MP_BOTS_MOST]; /* Each bot's, 0 until it told something. */

    size_t share_size; /* The message that waits for the next flush. */
    uint8_t share[OPENRAC_GAME_COPY_MESSAGE];
} link;

/* Reads a big-endian word. */
static uint32_t word_at(const uint8_t* bytes) {
    reader r = {bytes, 4};

    return (uint32_t)mp_net_rd_i32(&r);
}

/* Writes a sample's length, big endian. */
static void write_length(uint8_t* out, size_t length) {
    out[0] = (uint8_t)(length >> 8);
    out[1] = (uint8_t)length;
}

void mp_bot_link_tell(const uint8_t* sample, size_t length) {
    uint8_t message[TELL_HEADER + STATE_BODY_MAX];

    /* No sample of the game is this long. */
    if (length > STATE_BODY_MAX) {
        return;
    }

    state_word(message, (uint32_t)srv.session);
    memcpy(message + TELL_HEADER, sample, length);
    openrac_game_copy_tell(message, TELL_HEADER + length);
}

/* Gives `take` the samples of one shared message that are for this bot. */
static void take_shared(const uint8_t* message, size_t size, mp_bot_link_take take) {
    size_t at = 0;

    /* Each sample follows its own header. */
    while (size - at > SHARE_HEADER) {
        const size_t length = (size_t)message[at] << 8 | message[at + 1];
        const int32_t target = (int32_t)word_at(message + at + 2);
        const uint8_t* const sample = message + at + SHARE_HEADER;

        /* The player's game writes whole samples only. */
        if (length <= SAMPLE_CHANNEL || length > size - at - SHARE_HEADER) {
            return;
        }

        const int own = (int32_t)word_at(sample + SAMPLE_WHO) == srv.session;

        /* The bot takes what is for everybody or for itself, and not its own words. */
        if (!own && (target == 0 || target == srv.session)) {
            take(sample, length);
        }

        at += SHARE_HEADER + length;
    }
}

void mp_bot_link_hear(mp_bot_link_take take) {
    static uint8_t message[OPENRAC_GAME_COPY_MESSAGE];
    size_t size;

    /* After a long load many messages wait. */
    while ((size = openrac_game_copy_hear(message)) != 0) {
        take_shared(message, size, take);
    }
}

void mp_bot_link_reset(void) {
    link.count = 0;
    link.share_size = 0;
}

int mp_bot_link_owns(int32_t session) {
    /* A place with no bot has session 0. */
    if (session <= 0) {
        return 0;
    }

    /* A bot is known by the session it told. */
    for (int i = 0; i < MP_BOTS_MOST; i++) {
        /* It is one of this player's bots. */
        if (link.session[i] == session) {
            return 1;
        }
    }

    return 0;
}

/* Returns 1 for a movement packet that has not all its ticks: the whole one follows at once, and
 * no bot is in such a hurry. */
static int is_part(const uint8_t* sample, size_t length) {
    return length > SAMPLE_FLAGS && sample[SAMPLE_CHANNEL] == CHANNEL_PLAYER_STATE_STREAM
           && (sample[SAMPLE_FLAGS] & FLAGS_KIND) == FLAGS_PART;
}

void mp_bot_link_share(int32_t from, int32_t target, const uint8_t* sample, size_t length) {
    uint8_t* const out = link.share + link.share_size;

    /* Without a bot there is nobody to tell. */
    if (!mp_bots_run() || is_part(sample, length)
        || length > sizeof link.share - link.share_size - SHARE_HEADER) {
        return;
    }

    write_length(out, length);
    state_word(out + 2, (uint32_t)target);
    memcpy(out + SHARE_HEADER, sample, length);
    state_word(out + SHARE_HEADER + SAMPLE_WHO, (uint32_t)from);
    link.share_size += SHARE_HEADER + length;
}

/* Drops the waiting sample `i`. */
static void drop_waiting(int i) {
    link.count--;
    memmove(
        link.waiting + i, link.waiting + i + 1, (size_t)(link.count - i) * sizeof *link.waiting
    );
}

/* Keeps a bot's sample for the server. */
static void keep(int32_t bot, const uint8_t* sample, size_t length, int64_t now) {
    /* The server would refuse one this long. */
    if (length > STATE_SAMPLE_MAX) {
        return;
    }

    /* The oldest is worth the least. */
    if (link.count == WAITING) {
        drop_waiting(0);
    }

    struct waiting_sample* const place = &link.waiting[link.count++];

    *place = (struct waiting_sample){.since = now, .bot = bot, .length = length};
    memcpy(place->bytes, sample, length);
}

void mp_bot_link_confirm(int32_t bot, uint32_t generation, uint32_t sequence) {
    /* From the back, as each drop moves those behind it. */
    for (int i = link.count; i-- > 0;) {
        const struct waiting_sample* const sample = &link.waiting[i];
        /* The counter wraps, so only differences can be compared. */
        const uint32_t later = sequence - word_at(sample->bytes + 4);

        /* The answer names the newest sample, and those before it are out of date. */
        if (sample->bot == bot && word_at(sample->bytes) == generation && later <= INT32_MAX) {
            drop_waiting(i);
        }
    }
}

/* Sends the server one body. Returns 1 when it went over UDP, 0 over TCP. */
static int send_body(const uint8_t* body, size_t size, int tcp) {
    /* UDP comes first: it does not wait for what got lost. */
    if (!tcp && openrac_online.state_send && openrac_online.state_send(body, size)) {
        return 1;
    }

    /* TCP is the way left, while its queue has room. */
    if (srv.stream && mp_net_srv_room(size)) {
        mp_net_srv_begin(PACKET_RELAY_STATE, -1);
        mp_net_srv_bytes(body, size);
        mp_net_srv_end();
    }

    return 0;
}

/* Tells whether a sample goes along now. */
static int is_due(const struct waiting_sample* sample, int tcp, int64_t now) {
    /* Over TCP a sample goes once, and only when UDP had its time. */
    if (tcp) {
        return !sample->over_tcp && now - sample->since >= TCP_MS;
    }

    return sample->sends < FIRST_SENDS || now - sample->sent_ms >= RESEND_MS;
}

/* Sends the samples that are due, in as many bodies as they take, the oldest first. */
static void send_due(int tcp, int64_t now) {
    uint8_t body[STATE_BODY_MAX] = {0, 0, 0, 0, BOT_BUNDLE};
    size_t size = BODY_HEADER;

    /* The oldest first, so the server gets them in order. */
    for (int i = 0; i < link.count; i++) {
        struct waiting_sample* const sample = &link.waiting[i];

        /* It waits for its answer. */
        if (!is_due(sample, tcp, now)) {
            continue;
        }

        /* A full body goes, and the next one begins. */
        if (size + BOT_HEADER + sample->length > sizeof body) {
            send_body(body, size, tcp);
            size = BODY_HEADER;
        }

        write_length(body + size, sample->length);
        state_word(body + size + 2, (uint32_t)sample->bot);
        memcpy(body + size + BOT_HEADER, sample->bytes, sample->length);
        size += BOT_HEADER + sample->length;
        sample->sent_ms = now;
        sample->sends++;
        sample->over_tcp |= tcp;
    }

    /* Without UDP the samples went over TCP, which loses nothing. */
    if (size > BODY_HEADER && !send_body(body, size, tcp) && !tcp) {
        link.count = 0;
    }
}

/* Takes what every bot told since the last call. */
static void take_told(mp_bot_link_take take, int64_t now) {
    static uint8_t message[OPENRAC_GAME_COPY_MESSAGE];

    /* Each bot has a pipe of its own. */
    for (int i = 0; i < MP_BOTS_MOST; i++) {
        openrac_game_copy* const copy = mp_bots_copy(i);
        size_t size;

        /* A bot that ended owns no session. */
        if (copy == NULL) {
            link.session[i] = 0;
            continue;
        }

        /* All that it told since the last update. */
        while ((size = openrac_game_copy_receive(copy, message)) != 0) {
            uint8_t* const sample = message + TELL_HEADER;

            /* A stamp and a message are the least. */
            if (size <= TELL_HEADER + SAMPLE_CHANNEL) {
                continue;
            }

            const size_t length = size - TELL_HEADER;
            const int32_t target = (int32_t)word_at(sample + SAMPLE_WHO);

            link.session[i] = (int32_t)word_at(message);

            /* What is for one of this machine's players needs no server. */
            if (target != srv.session && !mp_bot_link_owns(target)) {
                keep(link.session[i], sample, length, now);
            }

            mp_bot_link_share(link.session[i], target, sample, length);

            /* What is for this console's player is played here. */
            if (target == 0 || target == srv.session) {
                state_word(sample + SAMPLE_WHO, (uint32_t)link.session[i]);
                take(sample, length);
            }
        }
    }
}

void mp_bot_link_frame(mp_bot_link_take take) {
    const int64_t now = mp_net_host_ms();

    /* Without a bot there is nothing to share. */
    if (!mp_bots_run()) {
        return;
    }

    take_told(take, now);

    /* Samples wait for each other, so that one message holds them all. */
    if (now - link.flush_ms < FLUSH_MS) {
        return;
    }

    link.flush_ms = now;

    /* One message holds everybody, and each bot leaves out its own. */
    for (int i = 0; i < MP_BOTS_MOST && link.share_size != 0; i++) {
        openrac_game_copy_send(mp_bots_copy(i), link.share, link.share_size);
    }

    link.share_size = 0;

    /* What is too old helps nobody. */
    while (link.count != 0 && now - link.waiting[0].since > KEEP_MS) {
        drop_waiting(0);
    }

    /* Repeats ride with new movement, and late ones go by themselves. */
    if (link.count != 0) {
        send_due(0, now);
        send_due(1, now);
    }
}
