/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bots of a host without a second game: the pipes to the copies are arrays here. One bot is
 * asked for, started and heard, its movement goes to the server until the server has it, and it
 * ends with the room. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "mp_bot.h"
#include "mp_bot_link.h"
#include "mp_net_internal.h"
#include "openrac/game_host.h"

#define HOST 7
#define BOT 9
#define WORLD 3
#define TICKET "0123456789abcdef0123456789abcdef"

/* A whole movement packet: its stamp, its target and what makes it one. */
#define SAMPLE_BYTES 48
#define SAMPLE_CHANNEL 15
#define GENERATION 1
#define SEQUENCE 20

/* More than the link's wait between two flushes. */
#define FLUSH_WAIT_US 40000

struct openrac_game_copy {
    int runs;
    uint8_t told[OPENRAC_GAME_COPY_MESSAGE]; /* What the bot said last. */
    size_t told_size;
    size_t heard_size; /* What it was sent last. */
};

static struct openrac_game_copy copies[MP_BOTS_MOST];
static int started, stopped, sent, taken;
static uint8_t sent_body[STATE_BODY_MAX];
static int32_t taken_from;
static char order[128];

int openrac_game_copy_possible(void) {
    return 1;
}

openrac_game_copy* openrac_game_copy_start(const char* const* variables) {
    snprintf(order, sizeof order, "%s", variables[0]);
    copies[started].runs = 1;

    return &copies[started++];
}

void openrac_game_copy_send(openrac_game_copy* copy, const void* message, size_t size) {
    (void)message;

    /* A place without a copy is allowed. */
    if (copy != NULL) {
        copy->heard_size = size;
    }
}

size_t openrac_game_copy_receive(openrac_game_copy* copy, void* out) {
    const size_t size = copy->told_size;

    memcpy(out, copy->told, size);
    copy->told_size = 0;

    return size;
}

void openrac_game_copy_tell(const void* message, size_t size) {
    memcpy(copies[0].told, message, size);
    copies[0].told_size = size;
}

size_t openrac_game_copy_hear(void* out) {
    (void)out;
    return 0;
}

int openrac_game_copy_runs(openrac_game_copy* copy) {
    return copy->runs;
}

void openrac_game_copy_stop(openrac_game_copy* copy) {
    stopped += copy != NULL;
}

int mp_bot(void) {
    return 0;
}

const char* mp_bot_ticket(void) {
    return "";
}

/* The line to the server. */
static int send_state(const uint8_t* body, size_t size) {
    memcpy(sent_body, body, size);
    sent++;

    return 1;
}

static void take(const uint8_t* sample, size_t length) {
    assert(length == SAMPLE_BYTES);
    taken_from = sample[11];
    taken++;
}

/* The bot moves: its game tells the host's one sample for everybody. */
static void move_bot(void) {
    uint8_t sample[SAMPLE_BYTES] = {0};

    sample[3] = GENERATION;
    sample[7] = SEQUENCE;
    sample[SAMPLE_CHANNEL] = CHANNEL_PLAYER_STATE_STREAM;
    srv.session = BOT;
    mp_bot_link_tell(sample, sizeof sample);
    srv.session = HOST;
}

/* One network update after the link's wait. */
static void update(void) {
    usleep(FLUSH_WAIT_US);
    mp_bot_link_frame(take);
}

static void starts_one(void) {
    /* Before the login nobody offers bots. */
    assert(mp_bots_offered() == 0);
    mp_bots_limit(4);
    assert(mp_bots_offered() == 4);

    /* A ticket nobody asked for starts nothing. */
    mp_bots_want(1, MP_BOT_HARD);
    mp_bots_ticket(TICKET);
    assert(started == 0);

    room.in = 1;
    room.host = srv.session = HOST;
    room.world = WORLD;
    mp_bots_frame();
    mp_bots_ticket(TICKET);
    assert(started == 1 && mp_bots_run());
    assert(strcmp(order, "OPENRAC_RAC3_BOT=" TICKET ",2,0") == 0);

    /* One was wanted, so no other is asked for. */
    mp_bots_ticket(TICKET);
    assert(started == 1);
}

static void moves_one(void) {
    openrac_online.state_send = send_state;
    move_bot();
    update();

    /* The host sees it at once, and the server gets it marked as a bot's. */
    assert(taken == 1 && taken_from == BOT && mp_bot_link_owns(BOT));
    assert(sent == 1 && sent_body[4] == 255);

    /* It goes along again until the server has it. */
    update();
    assert(sent == 2 && taken == 1);
    mp_bot_link_confirm(BOT, GENERATION, SEQUENCE);
    update();
    assert(sent == 2);
}

static void ends_with_room(void) {
    room.in = 0;
    mp_bots_frame();
    assert(stopped > 0 && !mp_bots_run());

    /* The next room may have them again, another server may not. */
    assert(mp_bots_offered() == 4);
    mp_bots_forget();
    assert(mp_bots_offered() == 0);
}

int test_bots(void) {
    starts_one();
    moves_one();
    ends_with_room();
    puts("rac3 bots: PASS");

    return 0;
}
