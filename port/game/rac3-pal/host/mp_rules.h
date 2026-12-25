/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A game server's rules and privacy policy, which the player accepts before the login there. The
 * offer of a server whose rules are not accepted ends the connection (mp_packets.c); this module
 * then reads the rules, the front end shows them, and the player's answer connects again or not. */
#ifndef OPENRAC_RAC3_MP_RULES_H
#define OPENRAC_RAC3_MP_RULES_H

#include <stdint.h>

#include "mp_status.h"

/* The most bytes of the rules, and of the privacy policy, with the zero after them. */
#define RULES_BYTES 1025

typedef struct {
    uint32_t id; /* 0: nothing to show; a new one for every question */
    int loading; /* the server is being asked */
    int failed;  /* it did not answer, or not with rules that can be shown */
    int review;  /* only to read: nothing waits for the answer */
    int changed; /* other rules were accepted there before */
    int locked;  /* the server asks for a password */
    int port;
    char host[254];
    char key[65];
    char name[33];
    char rules[RULES_BYTES], privacy[RULES_BYTES];
} mp_rules_view;

/* Returns what to show. It stands until the next call of this module. */
const mp_rules_view* mp_rules(void);

/* Whether the way into a server waits for the player's answer. The game's own waits stand still. */
int mp_rules_waiting(void);

/* Asks the player for the rules of the server at `host` and `port`, which has the TLS key `key`. */
void mp_rules_ask(const char* host, int port, const char* key);

/* Shows the rules of a server again, to read. */
void mp_rules_review(const char* host, int port);

/* The answer to the question `id`: accepted, or read again after a failure (1), or declined (0).
 * It is carried out at the next tick. */
void mp_rules_answer(uint32_t id, int accept);

/* Whether the player declined the rules of this server, which is then not asked by itself again. */
int mp_rules_declined(const char* host, int port);

/* Whether the player declined the rules of any server and has not changed their mind. */
int mp_rules_refused(void);

/* The player wants to play there after all, or logs in anew. */
void mp_rules_forget_answer(void);

/* Drops the question, when the player goes elsewhere. */
void mp_rules_close(void);

/* Takes the server's answer and the player's. Returns 1 when the way in is free again: accepted,
 * or to be tried again; -1 when the player declined; 0 otherwise. */
int mp_rules_tick(void);

/* Reads a status answer's rules into `view`. Returns 0 for one that cannot be shown. */
int mp_rules_read(mp_rules_view* view, const mp_status_job* job);

#endif
