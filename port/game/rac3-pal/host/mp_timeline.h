/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * When to play the ticks a remote player sent.
 *
 * Game: a remote player's packets wait in a buffer of a fixed, small size. When it is empty the player
 * stops. When it is too full, a packet of four ticks is thrown away.
 *
 * Here the buffer follows the connection. Each frame one tick is played. When data is late the last
 * buttons stay held for a moment, and the ticks that come later are played two in a frame until the
 * player is back in time. The delay grows when data keeps coming late and shrinks when there is
 * spare time. No tick is thrown away, unless the player is more than 200 ms behind. */
#ifndef OPENRAC_RAC3_MP_TIMELINE_H
#define OPENRAC_RAC3_MP_TIMELINE_H

#define TIMELINE_GUESS 120 /* ticks a player moves on without data, 2 s */

struct timeline {
    int running; /* the first packets are in and playing */
    int waited;  /* frames since the first tick was there, before the start */
    int dry;     /* frames without data, now */
    int calm;    /* frames since data was last late */
    int ahead;   /* guessed ticks whose real ones are still to be passed over */
    int grow;    /* ticks to hold, one now and then, so that the delay gets longer */
    int since;   /* frames since the last of those */
    int cushion; /* ticks of delay kept against late data */
    int even;    /* frames since data was last late, over a longer time */
    int trust;   /* so many of them, and the last spare tick goes too */
    int tight;   /* it went */
    int frame;   /* in the window below */
    int low;     /* the least ticks left in the window */
};

/* Begins again, as for a player who just appeared. */
void rac3_timeline_reset(struct timeline* t);

/* How many of the `ready` ticks to play this frame: 0 (hold the last buttons), 1, or more, of which
 * only the last is shown. Without `may_pass` this frame's tick cannot be passed over. */
int rac3_timeline_step(struct timeline* t, int ready, int may_pass);

#endif
