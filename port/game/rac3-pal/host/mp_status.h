/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * One question to a game server over a connection of its own (PACKET_STATUS), on a thread of its
 * own, so the game never waits. No player is named and nobody logs in. */
#ifndef OPENRAC_RAC3_MP_STATUS_H
#define OPENRAC_RAC3_MP_STATUS_H

#include <stdatomic.h>
#include <stdint.h>

/* The two questions: what the server's rules say, and what it is like now. */
enum {
    STATUS_RULES = 1,
    STATUS_BROWSER = 2
};

/* A question. The asker may read the answer once mp_status_done() says so. */
typedef struct {
    int size;     /* the answer's bytes after its length, 0 for no answer */
    int ping;     /* milliseconds from the question to the answer */
    char key[65]; /* the TLS key the server must have, "" for any; then the one it has */
    uint8_t reply[8192];

    /* The thread's own. */
    char host[254];
    int port, version;
    atomic_int state;
} mp_status_job;

/* Asks the server at `host` and `port`, whose TLS key must be `key` unless that is "". Returns the
 * question, or NULL when it could not be started. mp_status_drop() ends it. */
mp_status_job* mp_status_ask(const char* host, int port, const char* key, int version);

/* Whether the answer is there, or will not come. */
int mp_status_done(mp_status_job* job);

/* Gives the question back, answered or not. NULL is allowed. */
void mp_status_drop(mp_status_job* job);

#endif
