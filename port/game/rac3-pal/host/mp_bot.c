/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * A bot's own way into its player's room (mp_bot.h): past the menus by the first pad's Cross, the
 * login with the ticket, then the room. The menus run as fast as the machine can, the room and the
 * match in real time.
 *
 * A bot has nobody to answer a question, so it ends whenever it has nothing left to do: the room
 * closed, the server gave its place to a player, or it could not get in. Its player's game then
 * starts another when one is wanted. */
#include "mp_bot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exec.h"
#include "mp_front.h"
#include "mp_log.h"
#include "mp_menus.h"
#include "mp_room.h"
#include "openrac/game_copy.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"

/* The pad's Cross, and a stick at rest. */
#define PAD_CROSS 0x4000u
#define STICK_REST 0x80
/* In the menus Cross is held this many reads in every so many. */
#define PRESS_HELD 4
#define PRESS_EVERY 40

/* A bot that is in no room for this long gives up, in milliseconds. */
#define GIVE_UP_MS 90000
/* A bot whose room is gone waits this long for the lobby's own way out. */
#define ROOM_GONE_MS 2000
/* The time between two requests to a room or a server. */
#define ASK_EVERY_MS 1500

/* The multiplayer maps' programs (seen in game code: the map table). */
#define FIRST_MAP 40
#define LAST_MAP 49

/* The menus' list of profiles (measured). */
#define SCREEN_PROFILES 0

static struct {
    int read;
    char ticket[33]; /* Empty in a player's game. */
    enum mp_bot_skill skill;
    int number;
    int64_t since;    /* When it was last in a room, or began. */
    int been_in;      /* It has been in the room. */
    int64_t asked_ms; /* The last request. */
    unsigned reads;   /* The pad's reads in the menus. */
} bot;

/* Reads OPENRAC_RAC3_BOT, TICKET,SKILL,NUMBER, once. */
static void read_order(void) {
    if (bot.read) {
        return;
    }

    bot.read = 1;

    const char* order = openrac_env_string("OPENRAC_RAC3_BOT");
    int skill = MP_BOT_NORMAL, number = 0;

    /* A player's game has none. */
    if (order == NULL || sscanf(order, "%32[0-9a-f],%d,%d", bot.ticket, &skill, &number) < 1) {
        bot.ticket[0] = 0;
        return;
    }

    bot.skill = skill >= 0 && skill < MP_BOT_SKILLS ? (enum mp_bot_skill)skill : MP_BOT_NORMAL;
    bot.number = number >= 0 && number < MP_BOTS_MOST ? number : 0;
}

int mp_bot(void) {
    read_order();

    return bot.ticket[0] != 0;
}

const char* mp_bot_ticket(void) {
    return bot.ticket;
}

enum mp_bot_skill mp_bot_skill(void) {
    return bot.skill;
}

int mp_bot_number(void) {
    return bot.number;
}

/* Ends the bot's game and says why in the log, which is its player's. */
static void leave(const char* why) {
    rac3_mp_log("[info] rac3: bot %d ends: %s\n", bot.number + 1, why);
    fflush(NULL);
    _Exit(0);
}

/* Ends the bot when it is in no room and has no way into one. */
static void watch_room(void) {
    const int64_t now = mp_net_host_ms();

    if (room.in) {
        bot.been_in = 1;
        bot.since = now;
        return;
    }

    if (bot.since == 0) {
        bot.since = now;
    }

    /* The way back into a room is a new ticket, which only its player's game can ask for. */
    if (bot.been_in && now - bot.since > ROOM_GONE_MS) {
        leave("it is out of the room");
    } else if (now - bot.since > GIVE_UP_MS) {
        leave("it found no way into the room");
    }
}

/* Returns 1 while the list of profiles is open with no message over it. */
static int profiles_open(void) {
    const gaddr mgr = GREF(gaddr, SCREEN_MANAGER);
    gaddr screen = 0;

    return mgr != 0 && GREF(int32_t, mgr + MGR_POPUP) < 0
           && rac3_mp_ui_screen(&screen) == SCREEN_PROFILES;
}

/* Plays the bot's pad: the menus here, the match in mp_bot_brain.c. */
static int play_pad(int port, uint16_t* buttons, uint8_t analog[4]) {
    *buttons = 0xFFFF;
    memset(analog, STICK_REST, 4);

    /* One player, one pad. */
    if (port != 0) {
        return 0;
    }

    watch_room();

    const int program = openrac_game_loaded_overlay();

    /* What waits for a server's answer needs real time. */
    openrac_game_runs_ahead = !room.in && !hub.stream && !srv.stream;

    if (program >= FIRST_MAP && program <= LAST_MAP) {
        mp_bot_play(program, buttons, analog);
    } else if (!rac3_front_shown() && !profiles_open() && bot.reads++ % PRESS_EVERY < PRESS_HELD) {
        /* Every page up to the online menu goes on with Cross, and the list of profiles by itself
         * (mp_standins.c). */
        *buttons = (uint16_t)~PAD_CROSS;
    }

    return 1;
}

void mp_bot_install(void) {
    if (!mp_bot()) {
        return;
    }

    openrac_game_copy_settle();
    openrac_game_driven_pad = play_pad;
    openrac_game_runs_ahead = 1;
}

enum mp_bot_wish mp_bot_wishes(void) {
    const int64_t now = mp_net_host_ms();

    /* A request takes a moment, and its answer changes what is wished. */
    if (now - bot.asked_ms < ASK_EVERY_MS) {
        return MP_BOT_WAIT;
    }

    enum mp_bot_wish wish = MP_BOT_WAIT;

    if (!room.in) {
        wish = bot.been_in ? MP_BOT_WAIT : MP_BOT_FOLLOW;
    } else if (rac3_room_phase() == RAC3_ROOM_STAGING && !rac3_room_ready_here()) {
        wish = MP_BOT_READY;
    } else if (rac3_room_phase() == RAC3_ROOM_RESULTS) {
        wish = MP_BOT_AGAIN;
    }

    if (wish != MP_BOT_WAIT) {
        bot.asked_ms = now;
    }

    return wish;
}
