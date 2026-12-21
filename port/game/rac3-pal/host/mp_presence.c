/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the player does in Up Your Arsenal's multiplayer, as one line of words for the launcher's
 * Discord presence (game_host.h, openrac_game_presence): the stage (menus, lobby, creating a game,
 * staging, starting, match, results), the mode, the map's level number and the players. It only
 * reads: the program loaded, the menus' current screen (mp_ui.c), the room (mp_room.c, mp_net.c)
 * and the game's settings object. A value it cannot read is left out. Room codes, servers and
 * names never go into the line. */
#include <stdint.h>
#include <stdio.h>

#include "exec.h"
#include "mp_room.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

/* mp_net.c: this console's session and the room host's, 0 outside an online room. */
int32_t rac3_mp_net_session(void);
int32_t rac3_mp_net_host(void);
/* mp_ui.c: the menus' current screen id, -1 for none, and its object. */
int32_t rac3_mp_ui_screen(gaddr* object);
/* mp_ui.c: the game's settings object, 0 outside a game being set up or played. */
gaddr rac3_mp_ui_settings(void);

/* The settings object's fields (port/game/rac3-pal/docs/MP_PROTOCOL.md, OBJECT_GAME_SETTINGS). */
#define SETTINGS_STATE 0x0F0u     /* each slot's state, slot 0 the host's */
#define SETTINGS_PLAYERS 0x178u   /* the player count */
#define SETTINGS_LEVEL 0x17Cu     /* the map's level, 40 to 55 */
#define SETTINGS_MODE 0x180u      /* the game mode */
#define SETTINGS_TEAM_PLAY 0x19Du /* 1 when the mode plays in teams */

#define STATE_STARTED 7 /* slot 0 from the host's START on */

#define MENU_PROGRAM 39 /* level 39: the menus and the lobby */
#define FIRST_MAP 40    /* Bakisi Isles; the maps run to LAST_MAP, 50 on for split screen */
#define LAST_MAP 55

/* The menus' screens (seen in game code: L39_00686810 makes each id's, and the titles are the
 * texts each constructor asks for). */
#define SCREEN_CREATE 12       /* the online CREATE GAME page */
#define SCREEN_ADVANCED 13     /* its advanced options */
#define SCREEN_RESULTS 18      /* the scoreboard after a match */
#define SCREEN_LOCAL_CREATE 21 /* the LOCAL PLAY page: map and mode */
#define SCREEN_LOCAL_TEAMS 22  /* alternate local staging */
#define SCREEN_LOCAL_START 23  /* its players, with START */
#define SCREEN_STAGING 33      /* the staging room */

/* The staging screen's MaxPlayers, which its "PLAYER n/m" line prints (seen in game code:
 * L39_006C20B0). */
#define STAGING_MAX_PLAYERS 0x2F8u

/* The most players a room was last seen to take, 0 when its staging screen was not seen. */
static int room_max;

/* Returns 1 when menu screen `id` is one only ONLINE PLAY opens: buddies, clans, finding a game,
 * quick play's page, the cities, the stats. */
static int online_screen(int32_t id) {
    /* Each online page's id. */
    switch (id) {
        case 2:  /* announcements */
        case 3:  /* ignored players */
        case 4:  /* buddies */
        case 5:  /* clan challenges */
        case 6:  /* another clan */
        case 7:  /* clan messages */
        case 8:  /* clan */
        case 9:  /* the player's clan */
        case 10: /* invite a buddy */
        case 15: /* find a game */
        case 16: /* a listed game */
        case 25: /* Online Play hub */
        case 26: /* game password */
        case 27: /* a player */
        case 28: /* a private message */
        case 30: /* recent players */
        case 31: /* a city's lobby */
        case 32: /* clan lobby alias */
        case 35: /* stats */
        case 36: /* the cities */
            return 1;
        default:
            return 0;
    }
}

/* Returns 1 while this console is in an online room. */
static int online_room(void) {
    return rac3_mp_net_session() != 0 && rac3_mp_net_host() != 0;
}

/* Returns the name of the settings object's game mode, NULL for one the staging screen has no name
 * for (seen in game code: L39_006C20B0, which names team play in mode 2 apart). */
static const char* mode_name(gaddr settings) {
    /* The game's own numbers, in the order of the CREATE page's choices. */
    switch (GREF(int32_t, settings + SETTINGS_MODE)) {
        case 0:
            return "siege";
        case 1:
            return "ctf";
        case 2:
            return GREF(uint8_t, settings + SETTINGS_TEAM_PLAY) != 0 ? "team-deathmatch"
                                                                     : "deathmatch";
        default:
            return NULL;
    }
}

/* Returns the players in the game: the room's filled slots, or the settings' count in a local game
 * and on a disc whose room the port does not own. */
static int player_count(gaddr settings) {
    return rac3_room_active() ? rac3_room_count() : GREF(int32_t, settings + SETTINGS_PLAYERS);
}

/* Returns the stage shown by the menus' program, NULL while it cannot be told (between screens, or
 * as the program starts): the line said last then stands. */
static const char* menu_stage(gaddr settings) {
    gaddr screen = 0;
    const int32_t id = rac3_mp_ui_screen(&screen);

    /* The scoreboard comes before the room is let go, so it is asked for first. */
    if (id == SCREEN_RESULTS) {
        return "results";
    }

    /* In a room, slot 0's state tells START from waiting, whatever page is open over the room. */
    if (online_room() && settings != 0) {
        /* The room's size is on its staging screen alone, so it is kept for the match. */
        if (id == SCREEN_STAGING) {
            room_max = GREF(int32_t, screen + STAGING_MAX_PLAYERS);
        }

        /* After a match the settings still say started until the next room's staging screen. */
        if (GREF(int16_t, settings + SETTINGS_STATE) >= STATE_STARTED) {
            return id == SCREEN_STAGING ? "starting" : NULL;
        }

        return "staging";
    }

    /* Outside a room there is no size to remember. */
    room_max = 0;

    /* The pages that set a game up, then the online ones; the rest are the menus. */
    switch (id) {
        case -1:
            return NULL;
        case SCREEN_CREATE:
        case SCREEN_ADVANCED:
            return "creating";
        case SCREEN_LOCAL_CREATE:
        case SCREEN_LOCAL_TEAMS:
        case SCREEN_LOCAL_START:
            return "creating-local";
        default:
            return online_screen(id) ? "lobby" : "menus";
    }
}

/* Appends the game's mode, map and players to the `at` characters in `out`, each only when its
 * value is one the game has. */
static void write_game(char* out, int size, int at, int map, gaddr settings) {
    const char* mode = settings != 0 ? mode_name(settings) : NULL;

    /* A map's number the menus have a name for. */
    if (map >= FIRST_MAP && map <= LAST_MAP && at < size) {
        at += snprintf(out + at, (size_t)(size - at), " map=%d", map);
    }

    /* A mode the game names. */
    if (mode != NULL && at < size) {
        at += snprintf(out + at, (size_t)(size - at), " mode=%s", mode);
    }

    const int players = settings != 0 ? player_count(settings) : 0;

    /* A count outside a room's range is not the count yet. */
    if (players < 1 || players > RAC3_ROOM_MAX) {
        return;
    }

    /* The players in the game. */
    if (at < size) {
        at += snprintf(out + at, (size_t)(size - at), " players=%d", players);
    }

    /* The room's size, when its staging screen was seen and it holds the players counted. */
    if (online_room() && room_max >= players && room_max <= RAC3_ROOM_MAX && at < size) {
        snprintf(out + at, (size_t)(size - at), " max=%d", room_max);
    }
}

/* openrac_game_presence (game_host.h): the multiplayer executable's stage and game. */
int rac3_mp_presence(char* out, int size) {
    /* The single-player executable: the level line says where the player is. */
    if (rac3_exec_program() != RAC3_EXEC_MULTIPLAYER) {
        room_max = 0;
        out[0] = 0;
        return 1;
    }

    const int program = openrac_game_loaded_overlay();

    /* The executable's own start, or a level still being read: no program to ask yet. */
    if (program < MENU_PROGRAM || program > LAST_MAP) {
        return 0;
    }

    const gaddr settings = rac3_mp_ui_settings();

    /* Any program but the menus is a map, so a match runs. */
    if (program != MENU_PROGRAM) {
        const int at = snprintf(
            out, (size_t)size, "multiplayer stage=%s", online_room() ? "match" : "local-match"
        );

        write_game(out, size, at, program, settings);
        return 1;
    }

    const char* stage = menu_stage(settings);

    /* Between screens the last line stands. */
    if (stage == NULL) {
        return 0;
    }

    const int at = snprintf(out, (size_t)size, "multiplayer stage=%s", stage);

    /* Only a room has a game chosen; the pages before it still show the last game's settings. */
    if (online_room() && settings != 0) {
        write_game(out, size, at, GREF(int16_t, settings + SETTINGS_LEVEL), settings);
    }

    return 1;
}
