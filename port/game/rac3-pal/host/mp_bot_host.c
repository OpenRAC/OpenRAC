/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bots of this console's player (mp_bot.h): asks the server for a ticket for each bot that is
 * missing from the room, starts a copy of the game with it, and ends the copies when the room is no
 * longer this player's.
 *
 * Bots come one after another. Each start reads a level and unpacks it, and one at a time keeps
 * that work off the cores the player's picture needs. */
#include <stdio.h>
#include <string.h>

#include "mp_bot.h"
#include "openrac/game_copy.h"
#include "openrac/host_env.h"

/* A ticket: 32 hexadecimal digits. */
#define TICKET 32

/* The wait between two requests, in milliseconds: after a ticket (the server takes one a second and
 * drops the rest without a word), with no answer, and after "no place". */
#define NEXT_BOT_MS 1200
#define NO_ANSWER_MS 3000
#define NO_PLACE_MS 20000

/* The variables of a copy, and the null that ends their list. */
#define VARIABLES 7

static struct {
    int wanted;
    enum mp_bot_skill skill;
    int limit;       /* What the server allows, 0 before it says anything. */
    int offered;     /* The same, kept after a room for the next one. */
    int32_t world;   /* The room the bots are for, 0 until this console is in it. */
    int64_t next_ms; /* When the next request may go. */
    int asked;       /* A request waits for its answer. */
    openrac_game_copy* copy[MP_BOTS_MOST];
} bots;

openrac_game_copy* mp_bots_copy(int number) {
    return bots.copy[number];
}

int mp_bots_run(void) {
    /* One is enough. */
    for (int i = 0; i < MP_BOTS_MOST; i++) {
        /* This place holds a bot. */
        if (bots.copy[i] != NULL) {
            return 1;
        }
    }

    return 0;
}

int mp_bots_possible(void) {
    return openrac_game_copy_possible();
}

int mp_bots_welcome(void) {
    return bots.limit > 0;
}

int mp_bots_offered(void) {
    return bots.offered;
}

void mp_bots_forget(void) {
    bots.offered = 0;
}

void mp_bots_want(int count, enum mp_bot_skill skill) {
    bots.wanted = count < 0 ? 0 : count > MP_BOTS_MOST ? MP_BOTS_MOST : count;
    bots.skill = skill;
}

/* Takes the bots a test asks for, OPENRAC_RAC3_BOTS=COUNT,SKILL, in place of the menu's. */
static void read_test(void) {
    const char* const asked = openrac_env_string("OPENRAC_RAC3_BOTS");
    int count = 0, skill = MP_BOT_NORMAL;

    /* A text that makes no sense asks for nothing. */
    if (asked != NULL && sscanf(asked, "%d,%d", &count, &skill) >= 1 && skill >= 0
        && skill < MP_BOT_SKILLS) {
        mp_bots_want(count, (enum mp_bot_skill)skill);
    }
}

void mp_bots_limit(int most) {
    read_test();
    bots.limit = most > MP_BOTS_MOST ? MP_BOTS_MOST : most;
    bots.offered = bots.limit;
    bots.world = 0;
    bots.next_ms = 0;
    bots.asked = 0;
}

/* Returns the first bot with no copy, or -1 when as many as wanted run. Lets go of ended ones. */
static int missing_bot(void) {
    int runs = 0, first = -1;

    /* The ended copies give their places back. */
    for (int i = 0; i < MP_BOTS_MOST; i++) {
        /* A copy ends by itself when the server gives its place to a player. */
        if (bots.copy[i] != NULL && !openrac_game_copy_runs(bots.copy[i])) {
            openrac_game_copy_stop(bots.copy[i]);
            bots.copy[i] = NULL;
        }

        /* The lowest free number is the next one's. */
        if (bots.copy[i] != NULL) {
            runs++;
        } else if (first < 0) {
            first = i;
        }
    }

    const int most = bots.wanted < bots.limit ? bots.wanted : bots.limit;

    return runs < most ? first : -1;
}

/* Starts bot `number` with its ticket. Returns 0 when the system refuses. */
static int start_bot(int number, const char* ticket) {
    char order[64], server[300], profile[32], plain[64];
    const char* variables[VARIABLES] = {order, server, profile, "OPENRAC_NO_RENDER=1"};
    int count = 4;

    snprintf(order, sizeof order, "OPENRAC_RAC3_BOT=%s,%d,%d", ticket, bots.skill, number);
    snprintf(server, sizeof server, "OPENRAC_SERVER=%s:%d", srv.host, srv.port);
    snprintf(profile, sizeof profile, "OPENRAC_RAC3_PROFILE=Bot%d", number + 1);

    const char* const plain_server = openrac_env_string("OPENRAC_PLAIN_SERVER");

    /* A test's server without TLS is one for its bots too. */
    if (plain_server != NULL) {
        snprintf(plain, sizeof plain, "OPENRAC_PLAIN_SERVER=%.30s", plain_server);
        variables[count++] = plain;
    }

    /* A log of this game's messages wants those of its bots. */
    if (mp_net_log()) {
        variables[count++] = "OPENRAC_RAC3_NET_LOG=1";
    }

    variables[count] = NULL;
    bots.copy[number] = openrac_game_copy_start(variables);
    rac3_mp_log("[info] rac3: bot %d %s\n", number + 1, bots.copy[number] ? "starts" : "failed");

    return bots.copy[number] != NULL;
}

void mp_bots_ticket(const char* ticket) {
    const int64_t now = mp_net_host_ms();
    const int number = missing_bot();

    /* Only the answer to this console's own request starts anything. */
    if (!bots.asked) {
        return;
    }

    bots.asked = 0;

    /* The room is full, or the system starts nothing: both can change later. */
    if (strlen(ticket) != TICKET || number < 0 || !start_bot(number, ticket)) {
        bots.next_ms = now + NO_PLACE_MS;
        return;
    }

    bots.next_ms = now + NEXT_BOT_MS;
}

/* Ends every bot. */
static void stop_all(void) {
    /* A place without a copy is allowed. */
    for (int i = 0; i < MP_BOTS_MOST; i++) {
        openrac_game_copy_stop(bots.copy[i]);
        bots.copy[i] = NULL;
    }

    bots.limit = 0;
    bots.asked = 0;
}

void mp_bots_frame(void) {
    const int64_t now = mp_net_host_ms();

    /* The limit is this player's for as long as the room is. */
    if (bots.limit == 0) {
        return;
    }

    /* The limit can come before the room does. */
    if (bots.world == 0 && room.in && room.host == srv.session) {
        bots.world = room.world;
    }

    /* This player left the room, or another one hosts it now. */
    if (!room.in || room.world != bots.world || room.host != srv.session) {
        /* A broken link comes back to the same room, and its bots play on until then. */
        if (bots.world != 0 && !mp_resume_active()) {
            stop_all();
        }

        return;
    }

    /* A request whose answer got lost is asked again after a while. */
    if (now < bots.next_ms || missing_bot() < 0) {
        return;
    }

    bots.asked = 1;
    bots.next_ms = now + NO_ANSWER_MS;
    mp_net_srv_begin(PACKET_INVITE, 5);
    mp_net_srv_end();
}
