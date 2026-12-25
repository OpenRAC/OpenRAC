/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The playback of a remote player's ticks (mp_timeline.h). No game memory is used here. */

#include "mp_timeline.h"

#include <string.h>

#define PACKET 2 /* ticks in half a packet: the buffer swings by this much on a perfect line */
#define SPARE 1  /* ticks that may stay unused before the delay shrinks */
#define TRUST_FIRST 180 /* frames without late data before that last tick goes too */
#define TRUST_MOST 7200 /* the same after it was missed again and again, 2 min */
#define CUSHION_FIRST 1 /* ticks */
#define CUSHION_MOST 3  /* 50 ms: the rest of a gap is guessed, so that nobody is long behind */
#define GROW_AT_ONCE 2  /* the most one late packet adds */
#define GROW_UNSEEN 1   /* so much of it may be kept from the guess: a step back too small to see */
#define CALM 120        /* frames: late data less often than this does not change the delay */
#define GROW_EVERY 8    /* frames between two held ticks */
#define WINDOW 30       /* frames over which spare time is measured */
#define BURST 2         /* ticks over the cushion that are caught up at once */
#define TOO_LATE 12     /* ticks behind: too many to catch up by playing two a frame */
#define AHEAD_MOST 6    /* guessed ticks passed over later, the place is corrected for the rest */
#define START_PATIENCE 12 /* frames */

static int least(int a, int b) {
    return a < b ? a : b;
}

static int most(int a, int b) {
    return a > b ? a : b;
}

static void measure_again(struct timeline* t) {
    t->frame = 0;
    t->low = TOO_LATE;
}

void rac3_timeline_reset(struct timeline* t) {
    memset(t, 0, sizeof *t);
    t->cushion = CUSHION_FIRST;
    t->calm = CALM;
    t->trust = TRUST_FIRST;
    measure_again(t);
}

/* Nothing to play. Returns 0. */
static int run_dry(struct timeline* t) {
    t->dry++;
    t->ahead = least(t->ahead + 1, AHEAD_MOST);

    return 0;
}

/* Data is back after `dry` frames. Once in a while the guess hides that and the delay stays. When it
 * keeps happening the delay is too short by about that, or the other console is too slow. */
static void refill(struct timeline* t) {
    /* The last spare tick was needed after all: it is kept, and given up later next time. */
    if (t->tight) {
        t->tight = 0;
        t->trust = least(2 * t->trust, TRUST_MOST);
        t->ahead = most(t->ahead - SPARE, 0);
    }

    t->even = 0;

    if (t->calm < CALM) {
        const int more = least(t->dry, GROW_AT_ONCE);
        const int now = least(more, least(t->ahead, GROW_UNSEEN));

        t->cushion = least(t->cushion + more, CUSHION_MOST);
        t->ahead -= now;
        t->grow = least(t->grow + more - now, CUSHION_MOST);
    }

    t->calm = t->dry = 0;
    measure_again(t);
}

int rac3_timeline_step(struct timeline* t, int ready, int may_pass) {
    if (!t->running) {
        /* A new player: wait for the cushion, but not for ever. */
        if (ready <= 0 || (ready < PACKET + t->cushion && t->waited++ < START_PATIENCE)) {
            return 0;
        }

        t->running = 1;
    }

    if (ready <= 0) {
        return run_dry(t);
    }

    if (t->dry) {
        refill(t);
    }

    t->calm = least(t->calm + 1, CALM);
    t->even = least(t->even + 1, TRUST_MOST);

    /* Far behind, after a stop of this console or of the line: go to the newest ticks at once. */
    if (ready > TOO_LATE) {
        const int pass = ready - PACKET - t->cushion;

        t->ahead = t->grow = 0;
        measure_again(t);
        return pass;
    }

    /* Pass over what was guessed when newer ticks wait, and over a burst that is more than usual. */
    if (ready > 1 && ((t->ahead > 0 && ready > PACKET) || ready > PACKET + t->cushion + BURST)) {
        t->ahead = most(t->ahead - may_pass, 0);
        return 1 + may_pass;
    }

    t->ahead = 0;

    if (t->grow && ++t->since >= GROW_EVERY) {
        t->since = 0;
        t->grow--;
        return 0;
    }

    /* The least that was left over is time by which everything could have been played sooner. */
    t->low = least(t->low, ready - 1);

    if (++t->frame >= WINDOW) {
        const int trusted = t->even >= t->trust;
        const int spare = t->low - (trusted ? 0 : SPARE);

        measure_again(t);

        if (spare > 0) {
            t->cushion = most(least(t->cushion, spare) - 1, 0);
            t->grow = 0;
            t->ahead = spare;
            t->tight = trusted;
        }
    }

    return 1;
}
