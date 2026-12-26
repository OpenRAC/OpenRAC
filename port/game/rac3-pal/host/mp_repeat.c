/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bundle of movement packets on secure UDP (mp_repeat.h), big endian: a zero word, the number
 * of acks (u8), the acks (three words each), then each packet with its length (u16) in front. */

#include "mp_repeat.h"

#include <string.h>

#include "mp_bot_link.h"
#include "mp_net_internal.h"

#define REPEAT_PACKETS 32 /* Half a second of two local players and their events. */
#define OLDEST_MS 500     /* Older input is worth less than the room it takes. */
#define UNANSWERED_MS 250 /* This long without a newer ack, TCP takes the packets too. */
#define BUNDLE_ACKS 24    /* The server's largest room. */
#define BUNDLE_HEADER 5
#define ACK_BYTES 12
#define STAMP_BYTES 12
#define CHANNEL_BYTE 15 /* After the stamp, the relay kind, the flags and the class. */
#define NUMBER_BYTE 38  /* A movement packet's number, */
#define FLAGS_BYTE 39   /* and what it holds (mp_playback.c): */
#define FLAGS_FULL 0x01
#define FLAGS_SEAT 0x02
#define FLAGS_VIEW 0x0C
#define FLAGS_PART 0x08
#define CROWDED_MS 60          /* Answers this much later than the best one */
#define CROWDED_LATE_MS 150    /* for so long: the line fills up. */
#define CROWDED_FIRST_MS 60000 /* So long it gets less then, */
#define CROWDED_MOST_MS 600000 /* and four times as long each time, up to this. */
#define CROWDED_REPEAT_MS 160  /* Older packets are not repeated then. */

/* The newest packet always fits beside every ack. */
_Static_assert(ROOM_MAX <= BUNDLE_ACKS, "a bundle has an ack for every member");
_Static_assert(
    BUNDLE_HEADER + BUNDLE_ACKS * ACK_BYTES + 2 + STATE_SAMPLE_MAX <= STATE_BODY_MAX,
    "a bundle holds the largest packet"
);

static struct {
    struct {
        int64_t since;
        size_t length;
        uint8_t bytes[STATE_SAMPLE_MAX];
    } sample[REPEAT_PACKETS];

    unsigned count;    /* The oldest is first. */
    unsigned over_tcp; /* This many of the oldest went over TCP too. */

    uint32_t ack_generation, ack_sequence; /* The newest ack. */
    int answered;                          /* An ack moved on since the last packet, */
    int64_t answer_ms;                     /* and this is the first packet after that. */

    int64_t best_ms, late_ms;           /* The fastest answer, and since when they are late. */
    int64_t crowded_until, crowded_for; /* For mp_repeat_crowded(). */
} repeats;

static uint32_t word_at(const uint8_t* bytes) {
    reader r = {bytes, 4};

    return (uint32_t)mp_net_rd_i32(&r);
}

/* Drops the `n` oldest packets. */
static void drop_oldest(unsigned n) {
    repeats.count -= n;
    repeats.over_tcp -= n < repeats.over_tcp ? n : repeats.over_tcp;
    memmove(repeats.sample, repeats.sample + n, repeats.count * sizeof *repeats.sample);
}

/* Drops the parts of a packet that `sample` has all ticks of. One that ends with a state stays, as no
 * other has that. */
static void drop_parts(const uint8_t* sample, size_t length) {
    if (length <= FLAGS_BYTE || sample[CHANNEL_BYTE] != CHANNEL_PLAYER_STATE_STREAM) {
        return;
    }

    for (unsigned i = repeats.count; i-- > 0;) {
        const uint8_t* old = repeats.sample[i].bytes;

        if (old[CHANNEL_BYTE] != CHANNEL_PLAYER_STATE_STREAM
            || (old[FLAGS_BYTE] ^ sample[FLAGS_BYTE]) & FLAGS_SEAT) {
            continue;
        }

        if (old[NUMBER_BYTE] != sample[NUMBER_BYTE]
            || (old[FLAGS_BYTE] & (FLAGS_VIEW | FLAGS_FULL)) != FLAGS_PART) {
            return;
        }

        repeats.over_tcp -= i < repeats.over_tcp;
        repeats.count--;
        memmove(
            repeats.sample + i, repeats.sample + i + 1, (repeats.count - i) * sizeof *repeats.sample
        );
    }
}

void mp_repeat_reset(void) {
    memset(&repeats, 0, sizeof repeats);
}

void mp_repeat_add(const uint8_t* sample, size_t length, int64_t now) {
    /* With nothing to confirm the server has no answer to give. */
    if (repeats.answered || !repeats.count) {
        repeats.answer_ms = now;
    }

    repeats.answered = 0;
    drop_parts(sample, length);

    /* A full list loses its oldest packet. */
    if (repeats.count == REPEAT_PACKETS) {
        drop_oldest(1);
    }

    repeats.sample[repeats.count].since = now;
    repeats.sample[repeats.count].length = length;
    memcpy(repeats.sample[repeats.count].bytes, sample, length);
    repeats.count++;
}

size_t mp_repeat_pack(
    const struct state_ack* acks, int count, uint8_t* out, size_t capacity, int64_t now
) {
    size_t n = BUNDLE_HEADER + (size_t)count * ACK_BYTES;
    size_t total = n;
    unsigned first = repeats.count;
    const int64_t oldest = now - (mp_repeat_crowded(now) ? CROWDED_REPEAT_MS : OLDEST_MS);

    /* The newest packets go first into the room there is, the rest is dropped. */
    while (first && repeats.sample[first - 1].since > oldest
           && total + 2 + repeats.sample[first - 1].length <= capacity) {
        total += 2 + repeats.sample[--first].length;
    }

    drop_oldest(first);
    memset(out, 0, 4);
    out[4] = (uint8_t)count;

    /* The acks follow the header. */
    for (int i = 0; i < count; i++) {
        state_word(out + BUNDLE_HEADER + i * ACK_BYTES, acks[i].source);
        state_word(out + BUNDLE_HEADER + i * ACK_BYTES + 4, acks[i].generation);
        state_word(out + BUNDLE_HEADER + i * ACK_BYTES + 8, acks[i].sequence);
    }

    /* The packets follow the acks, the oldest first. */
    for (unsigned i = 0; i < repeats.count; i++) {
        const size_t length = repeats.sample[i].length;

        out[n] = (uint8_t)(length >> 8);
        out[n + 1] = (uint8_t)length;
        memcpy(out + n + 2, repeats.sample[i].bytes, length);
        n += 2 + length;
    }

    return n;
}

int mp_repeat_unanswered(int64_t now) {
    return now - repeats.answer_ms >= UNANSWERED_MS;
}

int mp_repeat_crowded(int64_t now) {
    return now < repeats.crowded_until;
}

/* Notes how long the answer to a packet took. */
static void note_answer(int64_t took, int64_t now) {
    if (!repeats.best_ms || took < repeats.best_ms) {
        repeats.best_ms = took > 0 ? took : 1;
    }

    if (took <= repeats.best_ms + CROWDED_MS || now < repeats.crowded_until) {
        repeats.late_ms = 0;
        return;
    }

    if (!repeats.late_ms) {
        repeats.late_ms = now;
    }

    /* A single late answer is only a spike. */
    if (now - repeats.late_ms >= CROWDED_LATE_MS) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: the line fills up answer=%d best=%d\n",
                (int)took,
                (int)repeats.best_ms
            );
        }

        repeats.crowded_for = repeats.crowded_for ? 4 * repeats.crowded_for : CROWDED_FIRST_MS;

        if (repeats.crowded_for > CROWDED_MOST_MS) {
            repeats.crowded_for = CROWDED_MOST_MS;
        }

        repeats.crowded_until = now + repeats.crowded_for;
        repeats.best_ms = repeats.late_ms = 0; /* The line may have become longer for good. */
    }
}

size_t mp_repeat_take(const uint8_t** sample) {
    while (repeats.over_tcp < repeats.count) {
        const unsigned i = repeats.over_tcp++;

        if (repeats.sample[i].bytes[CHANNEL_BYTE] == CHANNEL_PLAYER_STATE_STREAM) {
            *sample = repeats.sample[i].bytes;
            return repeats.sample[i].length;
        }
    }

    return 0;
}

void mp_repeat_confirm(uint32_t generation, uint32_t sequence, int64_t now) {
    /* On a long way the packet it names can be gone already. */
    repeats.answered |= generation != repeats.ack_generation || sequence != repeats.ack_sequence;
    repeats.ack_generation = generation;
    repeats.ack_sequence = sequence;

    /* The packet itself can be gone, but all before it have arrived too. */
    for (unsigned i = repeats.count; i-- > 0;) {
        const uint32_t later = sequence - word_at(repeats.sample[i].bytes + 4);

        if (word_at(repeats.sample[i].bytes) == generation && later <= INT32_MAX) {
            if (!later) {
                note_answer(now - repeats.sample[i].since, now);
            }

            drop_oldest(i + 1);
            return;
        }
    }
}

int mp_repeat_is_bundle(const uint8_t* body, size_t length) {
    return length >= BUNDLE_HEADER && !word_at(body);
}

size_t mp_repeat_next(const uint8_t* body, size_t length, size_t* offset, const uint8_t** sample) {
    /* The bundle ends here, or in the middle of a length. */
    if (length - *offset < 2) {
        return 0;
    }

    const size_t n = (size_t)body[*offset] << 8 | body[*offset + 1];

    /* A packet is its stamp and at least one byte. */
    if (n <= STAMP_BYTES || n > length - *offset - 2) {
        return 0;
    }

    *sample = body + *offset + 2;
    *offset += 2 + n;

    return n;
}

size_t mp_repeat_open(const uint8_t* body, size_t length, int64_t now) {
    /* A packet of today's form is not a bundle. */
    if (!mp_repeat_is_bundle(body, length)) {
        return 0;
    }

    const unsigned acks = body[4];
    const size_t first = BUNDLE_HEADER + (size_t)acks * ACK_BYTES;

    /* Acks alone are for the movement of this console's bots. */
    if (acks > BUNDLE_ACKS || first > length || (first == length && !acks)) {
        return 0;
    }

    size_t offset = first;
    const uint8_t* sample = NULL;

    /* Every packet is checked before the first one is used. */
    while (mp_repeat_next(body, length, &offset, &sample)) {
    }

    /* Bytes are left that are no packet. */
    if (offset != length) {
        return 0;
    }

    /* The server confirms this console's own packets under source 0, its bots' under theirs. */
    for (unsigned i = 0; i < acks; i++) {
        const uint8_t* ack = body + BUNDLE_HEADER + i * ACK_BYTES;

        if (!word_at(ack)) {
            mp_repeat_confirm(word_at(ack + 4), word_at(ack + 8), now);
        } else {
            mp_bot_link_confirm((int32_t)word_at(ack), word_at(ack + 4), word_at(ack + 8));
        }
    }

    return first;
}
