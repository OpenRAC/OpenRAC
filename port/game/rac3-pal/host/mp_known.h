/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game servers this player added by address, and those whose rules they accepted, kept on this
 * computer, the newest first. */
#ifndef OPENRAC_RAC3_MP_KNOWN_H
#define OPENRAC_RAC3_MP_KNOWN_H

#define KNOWN_MOST 64
/* The added ones: they share the game's 32 cities with the hub's. */
#define KNOWN_ADDED_MOST 16

typedef struct {
    char host[254];
    int port;
    int added;    /* the player gave its address */
    char key[65]; /* the TLS key and the digest of the rules accepted, "" for none */
    char policy[65];
    char name[33];
} mp_known_server;

/* Returns the servers and sets `count`. The list stands until the next change. */
const mp_known_server* mp_known(int* count);

/* Whether the rules `policy` of the server with the TLS key `key` were accepted, wherever it is. */
int mp_known_accepted(const char* key, const char* policy);

/* Whether the player added this server. */
int mp_known_added(const char* host, int port);

/* Whether other rules, or other keys, were accepted at this address. */
int mp_known_before(const char* host, int port);

/* Keeps that the player accepted `policy`. */
void mp_known_accept(
    const char* host, int port, const char* key, const char* policy, const char* name
);

/* Adds a server by address. Returns 0 when there are KNOWN_ADDED_MOST already. */
int mp_known_add(const char* host, int port);

/* Forgets a server and what was accepted there. */
void mp_known_remove(const char* host, int port);

#endif
