/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Local play in the front end (mp_front_local.h). The disc's screens keep their work: they hold the
 * players and the rules, start the match and leave the game. This file reads them, writes what the
 * first player chose, and presses their buttons. The second player keeps the disc's own ones:
 * Circle joins, Triangle leaves, L1 and R1 change the team, L2 and R2 the skin, left and right the
 * profile. */
#include "mp_front_local.h"

#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_parts.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "mp_ui_parts.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))

/* The room's object (seen in game code: func_L39_006AD9A0, func_L39_006AE3D8). It has places for four
 * players: each one's pad, whether it is taken, the name, the skin, the team and the profile, -1
 * for none; then how many teams and profiles there are. */
#define ROOM_PLACES 4u
#define ROOM_PADS 0x2A8u
#define ROOM_PLACE_OF 0x2B8u /* the place of each pad's player, -1 for none */
#define ROOM_TAKEN 0x2D8u
#define ROOM_NAMES 0x2DCu
#define ROOM_NAME_BYTES 0x20u
#define ROOM_SKINS 0x35Cu
#define ROOM_TEAMS 0x36Cu
#define ROOM_PROFILES 0x37Cu
#define ROOM_TEAM_COUNT 0x390u
#define ROOM_PROFILE_COUNT 0x394u
#define ROOM_START 3 /* the widget of its START */

/* tNW_GameSettings: the level, the mode and whether Deathmatch has teams. */
#define SETTINGS_LEVEL 0x17Cu
#define SETTINGS_MODE 0x180u
#define SETTINGS_TEAMS 0x19Du

/* In a profile's record (NET_PROFILES): the name, and the byte that is 1 for one in use (func_L39_006AE8F8). */
#define PROFILE_BYTES 0x1F0u
#define PROFILE_NAME 0x1Du
#define PROFILE_NAME_LENGTH 16
#define PROFILE_USED 0xECu
#define PROFILES_MOST 8

/* A pad's record: the buttons that went down, and whether it is connected (mp_ui.c). */
#define PAD_BYTES 0x5C0u
#define PAD_PRESSED 0x1C4u
#define PAD_CONNECTED 0x558u
#define PAD_CIRCLE 0x20u
#define PAD_RIGHT 0x2000u
#define PAD_LEFT 0x8000u

#define TEXT_LOCAL_PLAY 0x0F58 /* the disc's name of a local game */

static int g_stage = OPENRAC_FRONT_STAGE_NONE;

/* The profile a player chose, until the room reads the pads. */
static struct {
    int waits;
    gaddr place;
    int profile;
} g_choice;

/* ---- Where the game is ---- */

int rac3_front_local_stage(void) {
    gaddr object = 0;

    switch (rac3_mp_ui_screen(&object)) {
        case -1:
            /* The lobby comes back from a match without a screen, and nothing is up yet. */
            g_stage = rac3_front_shown() ? g_stage : OPENRAC_FRONT_STAGE_NONE;
            break;
        case SCREEN_LOCAL_CREATE:
            g_stage = OPENRAC_FRONT_STAGE_MENU;
            break;
        case SCREEN_LOCAL_STAGING:
            g_stage = OPENRAC_FRONT_STAGE_ROOM;
            break;
        case SCREEN_RESULTS:
            /* An online match has the same screen. */
            g_stage = GREF(int32_t, NET_LOCAL_PLAY) != 0 ? OPENRAC_FRONT_STAGE_RESULTS
                                                         : OPENRAC_FRONT_STAGE_NONE;
            break;
        default:
            g_stage = OPENRAC_FRONT_STAGE_NONE;
            break;
    }

    return g_stage;
}

int rac3_front_local(void) {
    return g_stage != OPENRAC_FRONT_STAGE_NONE;
}

/* Returns the room's object, 0 when it is not the screen. */
static gaddr room_object(void) {
    gaddr object = 0;

    return rac3_mp_ui_screen(&object) == SCREEN_LOCAL_STAGING ? object : 0;
}

/* ---- The room ---- */

/* Returns whether somebody has place `place` of the room. */
static int taken(gaddr screen, gaddr place) {
    return GREF(uint8_t, screen + ROOM_TAKEN + place) != 0;
}

/* Writes the places of the players to `places`, the one with the first pad before the others.
 * Returns how many there are. */
static int list_places(gaddr screen, gaddr places[ROOM_PLACES]) {
    const int32_t first = GREF(int32_t, screen + ROOM_PLACE_OF);
    int count = 0;

    if (first >= 0 && first < (int32_t)ROOM_PLACES && taken(screen, (gaddr)first)) {
        places[count++] = (gaddr)first;
    }

    for (gaddr place = 0; place < ROOM_PLACES; place++) {
        if ((int32_t)place != first && taken(screen, place)) {
            places[count++] = place;
        }
    }

    return count;
}

/* Lists the profiles in use, in the order the room counts them. */
static void fill_profiles(openrac_front_state* state) {
    static char names[PROFILES_MOST][33];
    static const char* pointers[PROFILES_MOST];
    int count = 0;

    for (gaddr n = 0; n < PROFILES_MOST; n++) {
        const gaddr record = NET_PROFILES + n * PROFILE_BYTES;

        if (GREF(uint8_t, record + PROFILE_USED) != 0) {
            mp_text_utf8(
                names[count],
                sizeof names[count],
                (const char*)G(record + PROFILE_NAME),
                PROFILE_NAME_LENGTH,
                rac3_front_letters()
            );
            pointers[count] = names[count];
            count++;
        }
    }

    state->profiles = pointers;
    state->profile_count = count;
}

/* Fills the game itself: its map, mode and rules. The settings stay after the match, so the results
 * name it too. */
static void fill_game(openrac_front_match* match) {
    const gaddr settings = GREF(gaddr, GAME_SETTINGS);

    if (settings == 0) {
        return;
    }

    match->map = GREF(int16_t, settings + SETTINGS_LEVEL) - FRONT_FIRST_LEVEL;
    match->mode = GREF(int32_t, settings + SETTINGS_MODE);
    match->team_play =
        match->mode != FRONT_DEATHMATCH || GREF(uint8_t, settings + SETTINGS_TEAMS) != 0;
    rac3_front_text(match->name, sizeof match->name, TEXT_LOCAL_PLAY);
    rac3_front_write_map_name(match->map_name, sizeof match->map_name, match->map, 0);
    rac3_front_copy(
        match->mode_name,
        sizeof match->mode_name,
        rac3_front_mode_name(match->mode, match->team_play)
    );
    rac3_front_describe_new(match);
}

void rac3_front_fill_local(openrac_front_state* state) {
    static openrac_front_person people[ROOM_PLACES];
    const gaddr screen = room_object();
    openrac_front_match* match = &state->match;
    gaddr places[ROOM_PLACES];

    fill_game(match);

    if (screen == 0) {
        return;
    }

    const int count = list_places(screen, places);

    match->teams = match->team_play ? GREF(int32_t, screen + ROOM_TEAM_COUNT) : 0;
    match->host = match->can_start = 1;
    match->players = match->ready = count;
    match->most = mp_net_map_seats(match->map);
    match->countdown = -1;
    match->my_team = -1;
    memset(people, 0, sizeof people);

    for (int n = 0; n < count; n++) {
        const gaddr place = places[n];
        openrac_front_person* person = &people[n];

        person->key = 1u + place;
        person->slot = n;
        person->flags = OPENRAC_FRONT_SELF | OPENRAC_FRONT_READY;
        person->flags |= n > 0 ? OPENRAC_FRONT_SECOND_SEAT : 0u;
        person->ping = -1;
        person->platform = OPENRAC_FRONT_NO_CARD;
        person->team = match->team_play ? GREF(int32_t, screen + ROOM_TEAMS + 4u * place) : -1;
        person->skin = GREF(int32_t, screen + ROOM_SKINS + 4u * place);
        person->profile = GREF(int32_t, screen + ROOM_PROFILES + 4u * place);
        mp_text_utf8(
            person->name,
            sizeof person->name,
            (const char*)G(screen + ROOM_NAMES + ROOM_NAME_BYTES * place),
            ROOM_NAME_BYTES - 1u,
            rac3_front_letters()
        );
        rac3_front_text(
            person->skin_name, sizeof person->skin_name, rac3_mp_ui_skin_text(person->skin)
        );
    }

    match->my_team = count > 0 ? people[0].team : -1;
    state->people = people;
    state->people_count = count;
    fill_profiles(state);
}

/* ---- What the players choose ---- */

/* Changes the team, the skin or the profile of the player on seat `seat`, 0 for the first. */
static void change_player(int kind, int seat, int value) {
    const gaddr screen = room_object();
    gaddr places[ROOM_PLACES];

    /* The player may have left while the list was open. */
    if (screen == 0 || seat < 0 || seat >= list_places(screen, places)) {
        return;
    }

    const gaddr place = places[seat];

    if (kind == OPENRAC_FRONT_DO_TEAM && value >= 0
        && value < GREF(int32_t, screen + ROOM_TEAM_COUNT)) {
        GREF(int32_t, screen + ROOM_TEAMS + 4u * place) = value;
    } else if (kind == OPENRAC_FRONT_DO_SKIN && rac3_mp_ui_skin_allowed(value, 0)) {
        GREF(int32_t, screen + ROOM_SKINS + 4u * place) = value;
    } else if (kind == OPENRAC_FRONT_DO_PROFILE && value >= -1
               && value < GREF(int32_t, screen + ROOM_PROFILE_COUNT)) {
        g_choice.waits = 1;
        g_choice.place = place;
        g_choice.profile = value;
    }
}

/* Presses the room's START, with the game's cursor on it. */
static void start_match(void) {
    const gaddr screen = room_object();

    if (screen != 0) {
        GREF(int32_t, mp_ui_widget(screen, ROOM_START) + WIDGET_MODE) = MODE_PICKED;
        mp_func_L39_0068B2F8((int)screen, ROOM_START, 0);
        rac3_mp_ui_press(GAME_CROSS);
    }
}

int rac3_front_local_command(const openrac_front_command* command) {
    gaddr screen = 0;
    const int shown = rac3_mp_ui_screen(&screen);

    if (!rac3_front_local()) {
        return 0;
    }

    switch (command->kind) {
        case OPENRAC_FRONT_DO_LEAVE_ONLINE:
            /* Back to the main menu. */
            rac3_mp_ui_press(shown == SCREEN_LOCAL_CREATE ? GAME_TRIANGLE : 0);
            break;
        case OPENRAC_FRONT_DO_CREATE_STEP:
            rac3_front_create_step(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_CREATE_GAME:
            if (shown == SCREEN_LOCAL_CREATE) {
                rac3_front_create_local(screen);
                rac3_mp_ui_press(GAME_CIRCLE);
            }

            break;
        case OPENRAC_FRONT_DO_TEAM:
        case OPENRAC_FRONT_DO_SKIN:
        case OPENRAC_FRONT_DO_PROFILE:
            change_player(command->kind, command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_START:
            start_match();
            break;
        case OPENRAC_FRONT_DO_LEAVE_GAME:
            /* The room asks before it closes; the results go straight to CREATE GAME. */
            if (shown == SCREEN_LOCAL_STAGING) {
                rac3_mp_ui_press(GAME_TRIANGLE);
            } else if (shown == SCREEN_RESULTS) {
                mp_func_L39_006A7928();
            }

            break;
        default:
            /* Nothing else has a use without a server. */
            break;
    }

    return 1;
}

/* ---- The pads ---- */

int rac3_front_local_keys_taken(void) {
    const gaddr screen = room_object();
    gaddr places[ROOM_PLACES];

    /* 2 is the keyboard. */
    return screen != 0 && list_places(screen, places) > 1
           && openrac_game_player_input(1, NULL, 0) == 2;
}

/* Each pad's buttons, kept while the room reads others. */
static uint32_t g_pressed[ROOM_PLACES];
static int g_pads_taken;

/* Returns the record of pad `n`. */
static gaddr pad_record(gaddr n) {
    return GREF(gaddr, ACTIVE_PAD) + n * PAD_BYTES;
}

/* Has the room give the player who chose a profile that one: a step to it from the one before, which
 * also loads its name, skin and controls. */
static void press_profile(gaddr screen) {
    const int32_t pad = GREF(int32_t, screen + ROOM_PADS + 4u * g_choice.place);

    if (!g_choice.waits) {
        return;
    }

    g_choice.waits = 0;

    if (!taken(screen, g_choice.place) || pad < 0 || pad >= (int32_t)ROOM_PLACES) {
        return;
    }

    /* No profile is reached from the first one. */
    const int back = g_choice.profile < 0;

    GREF(int32_t, screen + ROOM_PROFILES + 4u * g_choice.place) = back ? 0 : g_choice.profile - 1;
    GREF(uint32_t, pad_record((gaddr)pad) + PAD_PRESSED) = back ? PAD_LEFT : PAD_RIGHT;
}

void rac3_front_local_pads_take(gaddr screen) {
    gaddr places[ROOM_PLACES];

    if (!rac3_front_shown() || GREF(gaddr, ACTIVE_PAD) == 0) {
        return;
    }

    g_pads_taken = 1;

    for (gaddr n = 0; n < ROOM_PLACES; n++) {
        g_pressed[n] = GREF(uint32_t, pad_record(n) + PAD_PRESSED);
    }

    GREF(uint32_t, pad_record(0) + PAD_PRESSED) = 0;

    /* The first player lost their controller, and has it back: they join again by themselves. */
    const gaddr settings = GREF(gaddr, GAME_SETTINGS);

    if (GREF(int32_t, screen + ROOM_PLACE_OF) < 0 && settings != 0
        && GREF(uint8_t, pad_record(0) + PAD_CONNECTED) != 0
        && list_places(screen, places)
               < mp_net_map_seats(GREF(int16_t, settings + SETTINGS_LEVEL) - FRONT_FIRST_LEVEL)) {
        GREF(uint32_t, pad_record(0) + PAD_PRESSED) = PAD_CIRCLE;
    }

    press_profile(screen);
}

void rac3_front_local_pads_give(void) {
    for (gaddr n = 0; g_pads_taken && n < ROOM_PLACES; n++) {
        GREF(uint32_t, pad_record(n) + PAD_PRESSED) = g_pressed[n];
    }

    g_pads_taken = 0;
}
