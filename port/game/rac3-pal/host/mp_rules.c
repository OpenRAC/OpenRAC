/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Asks for a server's rules, keeps the question while the player reads, and saves the consent
 * (mp_known.c). What is saved is the digest of the text that was on the screen: a server that
 * changes it meanwhile is refused at the next offer, and its new rules are shown. */
#include "mp_rules.h"

#include <stdio.h>
#include <string.h>

#include "mp_known.h"
#include "mp_net_internal.h"
#include "mp_text.h"

/* The bits of a status answer's flags. */
#define STATUS_LOCKED 2

/* The player's answer, until the tick that carries it out. */
enum {
    NO_ANSWER,
    ACCEPTED,
    DECLINED
};

static struct {
    mp_rules_view view;
    mp_status_job* job; /* asking for the view, NULL otherwise */
    uint32_t last_id;
    int answer;
    char refused_host[254]; /* the server whose rules the player declined, "" none */
    int refused_port;
} rules;

const mp_rules_view* mp_rules(void) {
    return &rules.view;
}

int mp_rules_waiting(void) {
    return rules.view.id != 0 && !rules.view.review;
}

void mp_rules_close(void) {
    mp_status_drop(rules.job);
    rules.job = NULL;
    memset(&rules.view, 0, sizeof rules.view);
    rules.answer = NO_ANSWER;
}

/* Returns the number of a new question, never 0. */
static uint32_t next_id(void) {
    rules.last_id += rules.last_id == UINT32_MAX ? 2 : 1;

    return rules.last_id;
}

/* Opens a question and asks the server, whose key must be `key` unless that is "". */
static void open_question(const char* host, int port, const char* key, int review) {
    mp_rules_close();

    mp_rules_view* view = &rules.view;

    view->id = next_id();
    view->review = review;
    view->changed = !review && mp_known_before(host, port);
    view->port = port;
    snprintf(view->host, sizeof view->host, "%s", host);
    snprintf(view->key, sizeof view->key, "%s", key);

    rules.job = mp_status_ask(host, port, key, STATUS_RULES);
    view->loading = rules.job != NULL;
    view->failed = !view->loading;
}

void mp_rules_ask(const char* host, int port, const char* key) {
    rac3_mp_log("[info] rac3: online: the rules of %s:%d are not accepted yet\n", host, port);
    open_question(host, port, key, 0);
}

void mp_rules_review(const char* host, int port) {
    if (!mp_rules_waiting()) {
        open_question(host, port, "", 1);
    }
}

void mp_rules_answer(uint32_t id, int accept) {
    /* A press meant for the last question does not answer the next, nor one that still loads. */
    if (id == 0 || id != rules.view.id || (accept && rules.view.loading)) {
        return;
    }

    rules.answer = accept ? ACCEPTED : DECLINED;
}

int mp_rules_declined(const char* host, int port) {
    return rules.refused_host[0] != 0 && rules.refused_port == port
           && !strcmp(rules.refused_host, host);
}

int mp_rules_refused(void) {
    return rules.refused_host[0] != 0;
}

void mp_rules_forget_answer(void) {
    rules.refused_host[0] = 0;
}

/* Reads one of the two texts. One that is blank or does not print cannot be agreed to. */
static int read_text(reader* r, char out[RULES_BYTES]) {
    return mp_net_field(r, out, RULES_BYTES) && mp_text_prints(out);
}

int mp_rules_read(mp_rules_view* view, const mp_status_job* job) {
    reader r = {job->reply, (size_t)job->size};
    char region[64];

    if (r.n < 7 || mp_net_rd_u8(&r) != PACKET_STATUS || mp_net_rd_u8(&r) != STATUS_RULES) {
        return 0;
    }

    view->locked = !!(mp_net_rd_u8(&r) & STATUS_LOCKED);
    mp_net_rd_i32(&r); /* the players */

    if (!mp_net_field(&r, view->name, sizeof view->name) || !mp_net_field(&r, region, sizeof region)
        || !read_text(&r, view->rules) || !read_text(&r, view->privacy)) {
        view->rules[0] = view->privacy[0] = 0;
        return 0;
    }

    if (view->name[0] != 0 && !mp_text_prints(view->name)) {
        view->name[0] = 0;
    }

    return 1;
}

/* Saves the consent to the text on the screen: the server's own digest is that of the rules, a
 * zero and the privacy policy. */
static int accept_shown(const mp_rules_view* view) {
    char text[2 * RULES_BYTES], policy[65];
    const size_t length = strlen(view->rules) + 1;
    const size_t whole = length + strlen(view->privacy);

    memcpy(text, view->rules, length);
    memcpy(text + length, view->privacy, whole - length);

    if (!openrac_transport_hash(text, whole, policy)) {
        return 0;
    }

    mp_known_accept(view->host, view->port, view->key, policy, view->name);

    return 1;
}

int mp_rules_tick(void) {
    mp_rules_view* view = &rules.view;

    if (rules.job != NULL && mp_status_done(rules.job)) {
        view->loading = 0;
        view->failed = !mp_rules_read(view, rules.job);
        snprintf(view->key, sizeof view->key, "%s", rules.job->key);
        mp_status_drop(rules.job);
        rules.job = NULL;
    }

    if (rules.answer == NO_ANSWER) {
        return 0;
    }

    const int accepted = rules.answer == ACCEPTED;

    if (view->review) {
        const mp_rules_view last = *view;

        /* Reading again after a failure, or done reading. */
        mp_rules_close();

        if (accepted && last.failed) {
            mp_rules_review(last.host, last.port);
        }

        return 0;
    }

    if (accepted && !view->failed && !accept_shown(view)) {
        view->id = next_id();
        view->failed = 1;
        rules.answer = NO_ANSWER;
        return 0;
    }

    if (!accepted) {
        snprintf(rules.refused_host, sizeof rules.refused_host, "%s", view->host);
        rules.refused_port = view->port;
    }

    mp_rules_close();

    /* After a failure the login itself is tried again: the key may have changed too. */
    return accepted ? 1 : -1;
}
