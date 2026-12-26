/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Level 39, the multiplayer menus, under the port. Its lobby is a screen manager with a stack of
 * screens: each frame its update reads one menu event from the pad and hands it to the screen on
 * top, then the 2D pass draws the elements the screens placed (seen in game code: L39_006862D0,
 * L39_00686138, L39_005D69C0). Three wraps (mp/libraries.tsv) sit on those:
 *
 * - online, the front end (mp_front.h) has the input and the picture, and the lobby under it sees
 *   only what the front end presses for it;
 * - offline, and before the front end is up, the screens are the game's own, with a mouse, a
 *   touch and a keyboard (mp_ui_pointer.c, mp_ui_keyboard.c), on a wide window
 *   (mp_ui_backdrop.c);
 * - after each update, waiting notices are shown (mp_ui_notices.c) and the front end's commands
 *   carried out (mp_front_drive.c).
 *
 * A fourth keeps the staging room's START to the port's room. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mp/game_protos.h"
#include "mp_bot.h"
#include "mp_front.h"
#include "mp_log.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_room.h"
#include "mp_ui_parts.h"
#include "mpui/words.h"
#include "openrac/host_env.h"
#include "openrac/player_login.h"

/* The profile each local player picked, -1 none, and the text of each skin's name (the table
 * func_L39_006C20B0 reads). */
#ifdef RAC3_PAL
#define LOCAL_PROFILES 0x00240370u
#define SKIN_TEXT_IDS 0x004B1710u
#else
#define LOCAL_PROFILES 0x002404F0u
#define SKIN_TEXT_IDS 0x004B1540u
#endif

#define SKIN_COUNT 22

/* The profiles' records and, in one, the byte of what is unlocked: 64 for skin 18, 128 for skin 21
 * (seen in game code: func_L39_006C38E0). */
#define PROFILES RAC3_MADDR(0x001FC6B0u)
#define PROFILE_BYTES 0x1F0u
#define PROFILE_UNLOCKS 0x50u

/* The staging screen: its START, whether that may be pressed, what kind of game it is (2 a clan's)
 * and whether it has teams (func_L39_006C38E0); and the settings' mode. */
#define STAGING_START_WIDGET 4
#define STAGING_START_ENABLED 0x2A8u
#define STAGING_KIND 0x2CCu
#define STAGING_TEAMS 0x2E5u
#define KIND_CLAN 2
#define SETTINGS_MODE 0x180u
#define MODE_SIEGE 2

/* The level of the first map. */
#define FIRST_MAP_LEVEL 40
/* The game's own licence page and the event that accepts it, Square (func_L39_006AF5D8). */
#define SCREEN_LICENCE 0x14
#define LICENCE_ACCEPT 8
#define LOCAL_STAGING_SEATS 0x2D8u
/* Its player of each pad's place, -1 none; and the settings' level (func_L39_006AE3D8). */
#define LOCAL_STAGING_PAD_PLAYERS 0x2B8u
#define SETTINGS_LEVEL 0x17Cu

/* The hub's commands that need the launcher's friends and clans. */
#define HUB_BUDDIES 4
#define HUB_CLAN 5

/* How many updates pass before the launcher is asked for them again. */
#define SOCIAL_RETRY 300

/* The pad records, one for each place of the two ports: ACTIVE_PAD holds the first's address. In
 * one, the buttons that went down, Circle and Cross among them, and the byte that is 1 while the
 * pad is connected. */
#define PADS 8u
#define PAD_BYTES 0x5C0u
#define PAD_PRESSED 0x1C4u
#define PAD_CIRCLE 0x20u
#define PAD_CROSS 0x40u
#define PAD_CONNECTED 0x558u

/* The pad record each player on this console plays with, 0 none (seen in game code:
 * func_L39_006C30A0; a match gives them to its heroes). */
#define FIRST_PLAYER_PAD (ACTIVE_PAD + 0xCu)
#define SECOND_PLAYER_PAD (FIRST_PLAYER_PAD + 4u)

/* menu_log.c: writes `text` to the menu log, as the font would have printed it at (`x`, `y`). */
void rac3_menu_log_text(float x, float y, gaddr text, int length);

/* The current screen's id and object since the last update, and whether it belongs to an online
 * room. */
static int g_owner = -1;
static gaddr g_screen;
static int g_room;

static int g_social = -1; /* whether the launcher answers for friends and clans, -1 unasked */
static int g_social_wait; /* the updates since it did not */
static int g_press;       /* the event the front end pressed for the player, 0 none */

/* ---- The screens ---- */

gaddr rac3_mp_ui_settings(void) {
    return GREF(gaddr, GAME_SETTINGS);
}

int32_t rac3_mp_ui_screen(gaddr* object) {
    const gaddr mgr = GREF(gaddr, SCREEN_MANAGER);

    /* The word is not the manager's until the program has written it. */
    if (mgr == 0 || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u) {
        return -1;
    }

    const int32_t current = GREF(int32_t, mgr + MGR_CURRENT);

    if (current < 0 || current >= (int32_t)((MGR_IDS - MGR_SCREENS) / 4u)) {
        return -1;
    }

    *object = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current);

    /* A screen in the making has no object. */
    if (*object == 0 || *object >= GUEST_RAM_SIZE - SCREEN_BYTES) {
        return -1;
    }

    return GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)current);
}

int mp_ui_top_screen(gaddr mgr, gaddr* screen) {
    *screen = 0;

    if (!mgr || mgr != GREF(gaddr, SCREEN_MANAGER) || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u) {
        return -1;
    }

    const int popup = GREF(int32_t, mgr + MGR_POPUP);
    const int top = popup >= 0 ? popup : GREF(int32_t, mgr + MGR_CURRENT);

    if (top < 0 || top >= (int)((MGR_IDS - MGR_SCREENS) / 4u)) {
        return -1;
    }

    const gaddr pointer = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)top);

    if (!pointer || pointer >= GUEST_RAM_SIZE - SCREEN_BYTES) {
        return -1;
    }

    *screen = pointer;

    return GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)top);
}

int mp_ui_interactive(gaddr mgr) {
    if (mgr == 0 || mgr > GUEST_RAM_SIZE - MGR_POPUP - 4u || GREF(int32_t, mgr + MGR_POPUP) >= 0) {
        return 0;
    }

    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);

    return id >= 0 && id == g_owner && screen == g_screen && mgr == GREF(gaddr, SCREEN_MANAGER);
}

int mp_ui_in_room(void) {
    return g_owner == SCREEN_STAGING && g_room;
}

int mp_ui_room_open(gaddr mgr) {
    return mp_ui_in_room() && openrac_game_loaded_overlay() == 39 && mp_ui_interactive(mgr)
           && rac3_room_phase() == RAC3_ROOM_STAGING;
}

void mp_ui_forget(void) {
    g_social = -1;
    g_owner = -1;
    g_screen = 0;
    g_room = 0;
}

/* ---- What a player may wear ---- */

int rac3_mp_ui_skin_text(int skin) {
    return skin >= 0 && skin < SKIN_COUNT ? GREF(int32_t, SKIN_TEXT_IDS + 4u * (gaddr)skin) : 0;
}

int rac3_mp_ui_skin_allowed(int skin, int local) {
    const int profile = GREF(int32_t, LOCAL_PROFILES + (gaddr)local * 4u);
    const int unlocks =
        profile >= 0 && profile < 8
            ? GREF(uint8_t, PROFILES + (gaddr)profile * PROFILE_BYTES + PROFILE_UNLOCKS)
            : 0;

    return skin >= 0 && skin < SKIN_COUNT && (skin != 18 || (unlocks & 64))
           && (skin != 21 || (unlocks & 128));
}

/* A clan game keeps its two teams as they are. */
int rac3_mp_ui_teams(void) {
    if (!mp_ui_in_room() || !rac3_room_team_play() || !GREF(uint8_t, g_screen + STAGING_TEAMS)
        || GREF(int32_t, g_screen + STAGING_KIND) == KIND_CLAN) {
        return 0;
    }

    return GREF(int32_t, GREF(gaddr, GAME_SETTINGS) + SETTINGS_MODE) == MODE_SIEGE ? 8 : 2;
}

/* ---- The pads of two players ---- */

/* Returns 1 when two players of this console are in the online room. */
static int two_in_room(void) {
    return rac3_room_active() && mp_net_local_players() == 2;
}

int rac3_mp_ui_pads_ready(void) {
    return !two_in_room() || GREF(gaddr, SECOND_PLAYER_PAD) != 0;
}

/* Gives the first player the pad the menus follow, and the second the first other one that is
 * connected. The game's own room waits for a press of the second, which the front end does not
 * pass on. */
static void share_pads(void) {
    const gaddr pads = GREF(gaddr, ACTIVE_PAD);

    /* Once a match starts, its players keep what they have. */
    if (pads == 0 || rac3_room_phase() != RAC3_ROOM_STAGING) {
        return;
    }

    /* Local Play may have left another pad here. */
    GREF(gaddr, FIRST_PLAYER_PAD) = pads;

    /* One player needs no other pad. */
    if (!two_in_room()) {
        return;
    }

    const gaddr held = GREF(gaddr, SECOND_PLAYER_PAD);

    /* The second player keeps a pad that is still there. */
    if (held != 0 && held != pads && GREF(uint8_t, held + PAD_CONNECTED) != 0) {
        return;
    }

    GREF(gaddr, SECOND_PLAYER_PAD) = 0;

    /* The places after the first player's, up to a pad that is connected. */
    for (gaddr n = 1; n < PADS && GREF(gaddr, SECOND_PLAYER_PAD) == 0; n++) {
        const gaddr pad = pads + n * PAD_BYTES;

        /* An empty place has no controller to give. */
        if (GREF(uint8_t, pad + PAD_CONNECTED) != 0) {
            GREF(gaddr, SECOND_PLAYER_PAD) = pad;
        }
    }

    /* Without a second pad this console is not ready, and the match waits for it. */
    if (GREF(gaddr, SECOND_PLAYER_PAD) == 0 && !rac3_room_is_host() && rac3_room_ready_here()) {
        rac3_room_toggle_ready();
    }
}

/* A pad joins the local setup with Circle (seen in game code: func_L39_006AE3D8). */
void rac3_mp_ui_hold_second_player(gaddr screen) {
    const gaddr settings = GREF(gaddr, GAME_SETTINGS);
    const gaddr pads = GREF(gaddr, ACTIVE_PAD);

    /* Most maps take two players. */
    if (settings == 0 || pads == 0
        || mp_net_map_seats(GREF(int32_t, settings + SETTINGS_LEVEL) - FIRST_MAP_LEVEL) >= 2) {
        return;
    }

    int players = 0;

    /* Who has joined already. */
    for (gaddr n = 0; n < PADS; n++) {
        players += GREF(int32_t, screen + LOCAL_STAGING_PAD_PLAYERS + 4u * n) >= 0;
    }

    /* Who asks to join in this update. */
    for (gaddr n = 0; n < PADS; n++) {
        const gaddr pad = pads + n * PAD_BYTES;
        const int joins = GREF(int32_t, screen + LOCAL_STAGING_PAD_PLAYERS + 4u * n) < 0
                          && GREF(uint8_t, pad + PAD_CONNECTED) != 0
                          && (GREF(uint32_t, pad + PAD_PRESSED) & PAD_CIRCLE) != 0;

        /* The first player may join, and no other. */
        if (joins && players > 0) {
            GREF(uint32_t, pad + PAD_PRESSED) &= ~(uint32_t)PAD_CIRCLE;
            rac3_mp_ui_notice(openrac_say("Two players cannot share the screen on this map."));
        }

        players += joins;
    }
}

/* Runs the game's staging check with no Circle or Cross in any pad: the front end has READY, and
 * the page Cross opens would stay unseen under it and hold the menus. */
static int staging_check_unpressed(gaddr screen_object) {
    const gaddr pads = GREF(gaddr, ACTIVE_PAD);
    const gaddr second = two_in_room() ? GREF(gaddr, SECOND_PLAYER_PAD) : 0;
    uint32_t pressed[PADS] = {0};
    uint8_t connected = 0;

    /* Take the two buttons out of every pad. */
    for (gaddr n = 0; pads != 0 && n < PADS; n++) {
        const gaddr word = pads + n * PAD_BYTES + PAD_PRESSED;

        pressed[n] = GREF(uint32_t, word);
        GREF(uint32_t, word) &= ~(uint32_t)(PAD_CIRCLE | PAD_CROSS);
    }

    /* The check takes a pad that is gone from its player. The match that starts would then have a
     * hero without one. */
    if (second != 0) {
        connected = GREF(uint8_t, second + PAD_CONNECTED);
        GREF(uint8_t, second + PAD_CONNECTED) = 1;
    }

    const int result = mp_func_L39_006C30A0__game(screen_object);

    /* Put back what was changed for the check. */
    if (second != 0) {
        GREF(uint8_t, second + PAD_CONNECTED) = connected;
    }

    /* The same for the buttons. */
    for (gaddr n = 0; pads != 0 && n < PADS; n++) {
        GREF(uint32_t, pads + n * PAD_BYTES + PAD_PRESSED) = pressed[n];
    }

    return result;
}

/* ---- The host's START ---- */

void rac3_mp_ui_press(int event) {
    g_press = event;
}

/* The game's cursor goes to its own START and Cross is pressed on it, so its countdown and its map
 * follow as they do offline. */
int rac3_mp_ui_start(void) {
    if (!mp_ui_room_open(GREF(gaddr, SCREEN_MANAGER)) || !rac3_room_is_host()
        || !rac3_mp_ui_pads_ready()) {
        return 0;
    }
    if (!rac3_room_start()) {
        mp_func_L39_00688340(SOUND_DENIED, 0, 0);
        return 0;
    }

    GREF(int32_t, mp_ui_widget(g_screen, STAGING_START_WIDGET) + WIDGET_MODE) = MODE_PICKED;
    mp_func_L39_0068B2F8((int)g_screen, STAGING_START_WIDGET, 0);
    g_press = GAME_CROSS;

    return 1;
}

/* The staging screen's check before it reads START (func_L39_006C30A0): the game counts the ready
 * players of its eight slots, the port's room those of all. It also reads READY from each
 * player's pad, which the front end does instead while it is up. */
int mp_func_L39_006C30A0(gaddr screen_object) {
    /* The game's own room gives the pads out by their presses. */
    if (rac3_front_shown()) {
        share_pads();
    }

    const int result = rac3_front_shown() ? staging_check_unpressed(screen_object)
                                          : mp_func_L39_006C30A0__game(screen_object);

    /* Without a room of the port's, the game's count stands. */
    if (GREF(gaddr, GAME_SETTINGS) == 0 || !rac3_room_is_host()) {
        return result;
    }

    static int last = -1;
    const int ready = rac3_room_ready_count(), count = rac3_room_count();

    GREF(uint8_t, (gaddr)screen_object + STAGING_START_ENABLED) = ready == count;

    if (ready != last) {
        last = ready;
        rac3_mp_log(
            "[info] rac3: room: %d ready of %d players: START %s\n",
            ready,
            count,
            ready == count ? "enabled" : "greyed"
        );
    }

    return result;
}

/* ---- Friends and clans in the game's hub ---- */

/* Returns whether the launcher answers for friends and clans (mp_social.c): it does not without an
 * account, or when the game was started alone. */
static int social_available(void) {
    if (g_social < 0 || (!g_social && ++g_social_wait >= SOCIAL_RETRY)) {
        char answer[4096];

        g_social = openrac_player_social("buddies", answer, sizeof answer) != 0;
        g_social_wait = 0;
    }

    return g_social == 1;
}

/* Returns whether widget `n` of the current screen can have the cursor. */
static int can_pick(int n) {
    const gaddr w = mp_ui_widget(g_screen, n);

    return w && GREF(int32_t, w + WIDGET_MODE) >= MODE_PICKED;
}

/* Greys BUDDIES and CLAN in the game's own hub while nothing answers for them, and moves the cursor
 * off them. */
static void grey_social(void) {
    if (g_owner != SCREEN_HUB || !g_screen || social_available()) {
        return;
    }

    for (int n = HUB_BUDDIES; n <= HUB_CLAN; n++) {
        if (can_pick(n)) {
            GREF(int32_t, mp_ui_widget(g_screen, n) + WIDGET_MODE) = MODE_DISABLED;
        }
    }

    const int focus = GREF(int32_t, g_screen + SCREEN_FOCUS);

    if (focus != HUB_BUDDIES && focus != HUB_CLAN) {
        return;
    }

    /* The command after them, or the first there is. */
    int to = can_pick(HUB_CLAN + 1) ? HUB_CLAN + 1 : 0;

    while (to <= HUB_CLAN && !can_pick(to)) {
        to++;
    }

    if (can_pick(to)) {
        mp_func_L39_0068B2F8((int)g_screen, to, 0);
    }
}

/* ---- The log ---- */

/* Returns whether OPENRAC_RAC3_MP_SCREENS asks for the lobby's screens in the log. */
static int screen_log_on(void) {
    static int on = -1;

    if (on < 0) {
        const char* env = openrac_env_string("OPENRAC_RAC3_MP_SCREENS");

        on = env != NULL && *env != 0 && *env != '0';
    }

    return on;
}

/* Logs the stack of screens when it changed: the ids up to the top one and the current screen's
 * focused widget (docs/port/MULTIPLAYER_LOBBY.md lists the ids). */
static void log_screens(gaddr mgr) {
    static char last[160];
    const int32_t current = GREF(int32_t, mgr + MGR_CURRENT);
    const int32_t popup = GREF(int32_t, mgr + MGR_POPUP);
    const int32_t top = popup > current ? popup : current;
    char line[160];
    int n = snprintf(line, sizeof line, "current %d popup %d ids", current, popup);

    for (int32_t i = 0; i <= top && i < 16 && n < (int)sizeof line - 8; i++) {
        n += snprintf(
            line + n, sizeof line - (size_t)n, " %#x", GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)i)
        );
    }

    if (current >= 0 && n < (int)sizeof line - 16) {
        const gaddr screen = GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)current);

        if (screen != 0) {
            snprintf(
                line + n, sizeof line - (size_t)n, " focus %d", GREF(int32_t, screen + SCREEN_FOCUS)
            );
        }
    }

    if (strcmp(line, last) != 0) {
        memcpy(last, line, sizeof last);
        rac3_mp_log("[info] rac3: mp screens: %s\n", line);
    }
}

/* Marks the menu log with where the menus are, for the scripted walks: two screens may print the
 * same text. A mark's place is one no text has. */
static void mark_menu_log(gaddr mgr) {
    if (!openrac_env_string("OPENRAC_RAC3_MENU_LOG")) {
        return;
    }

    const int popup = GREF(int32_t, mgr + MGR_POPUP);
    const int covered = popup >= 0 && popup < (int)((MGR_IDS - MGR_SCREENS) / 4u);
    const gaddr top = covered ? GREF(gaddr, mgr + MGR_SCREENS + 4u * (gaddr)popup) : g_screen;
    int locals = 0;

    for (gaddr i = 0; g_owner == SCREEN_LOCAL_STAGING && g_screen && i < 4u; i++) {
        locals += GREF(uint8_t, g_screen + LOCAL_STAGING_SEATS + i) != 0;
    }

    GFRAME(marker, 192);
    snprintf(
        (char*)G(marker),
        192,
        "@mp screen=%d popup=%d focus=%d locals=%d front=%d",
        g_owner,
        covered ? GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)popup) : -1,
        top && top < GUEST_RAM_SIZE - SCREEN_FOCUS - 4u ? GREF(int32_t, top + SCREEN_FOCUS) : -1,
        locals,
        openrac_front_screen()
    );
    rac3_menu_log_text(-1, -1, marker, -1);
}

/* ---- The wraps ---- */

/* The menu event read (func_L39_00686138): the pad's buttons as one event, with the menus' repeat.
 * The game reads any pad with it, so only the one the menus follow gets the port's input. */
int mp_func_L39_00686138(gaddr mgr, gaddr pad) {
    int event = mp_func_L39_00686138__game(mgr, pad);

    if (rac3_front_event(pad, event)) {
        const int pressed = (gaddr)pad == GREF(gaddr, ACTIVE_PAD) ? g_press : 0;

        g_press = pressed ? 0 : g_press;
        /* The staging room reads this button from the pad itself (func_L39_006C30A0). */
        GREF(uint32_t, (gaddr)pad + PAD_PRESSED) &= ~(uint32_t)PAD_CIRCLE;

        return pressed;
    }

    gaddr screen = 0;
    const int id = mp_ui_top_screen((gaddr)mgr, &screen);

    /* The player accepts a server's own rules on the way into it (mp_rules.c), once. */
    if (id == SCREEN_LICENCE) {
        return LICENCE_ACCEPT;
    }
    if (mp_ui_context() != NULL && mp_ui_owns_input((gaddr)mgr, (gaddr)pad, id, screen)) {
        event = mp_ui_pointer_event((gaddr)mgr, screen, id, event);

        if (id == SCREEN_KEYBOARD) {
            event = mp_ui_keyboard_pad(screen, event);
        }
    }

    if (event != 0 && screen_log_on()) {
        rac3_mp_log("[info] rac3: mp screens: event %d\n", event);
    }

    return event;
}

/* Learns the current screen after an update. */
static void follow_screen(void) {
    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);
    const int room = rac3_room_active();

    if (id == g_owner && screen == g_screen && (id != SCREEN_STAGING || room == g_room)) {
        return;
    }

    g_owner = id;
    g_screen = id >= 0 ? screen : 0;
    g_room = room;

    if (id == SCREEN_RESULTS && room) {
        rac3_room_results_open();
    } else if (id == SCREEN_LOCAL_STAGING || (mp_ui_in_room() && openrac_online.active)) {
        /* Local play needs the letters too, for the line under the pause menu. */
        mp_ui_keyboard_share();
    }
}

/* Gives the touch and the clipboard to the screen on top. The front end holds them while it is
 * up. */
static void hand_over_input(gaddr mgr) {
    static gaddr previous;
    static int previous_id = -1;
    gaddr top;
    const int id = mp_ui_top_screen(mgr, &top);
    const int changed = top != previous || id != previous_id;

    if (changed && mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui bind client=%d screen=%d object=%08x focus=%d popup=%d\n",
            rac3_room_my_client(),
            id,
            top,
            top ? GREF(int32_t, top + SCREEN_FOCUS) : -1,
            GREF(int32_t, mgr + MGR_POPUP) >= 0
        );
    }

    previous = top;
    previous_id = id;
    mp_ui_keyboard_keep(id == SCREEN_KEYBOARD ? top : 0);

    if (rac3_front_shown()) {
        return;
    }
    if (changed) {
        openrac_mp_ui_blur();
    }
    if (id >= 0 && mp_ui_input_active(openrac_mp_ui_input())) {
        openrac_mp_ui_bind(mp_ui_context(), 39, top, id == SCREEN_KEYBOARD);

        if (id == SCREEN_KEYBOARD) {
            mp_ui_keyboard_layout(top);
        }
    } else {
        openrac_mp_ui_blur();
    }
}

/* The manager's update, with the port's part before and after it. */
static void update_screens(gaddr mgr) {
    mp_ui_sync();
    mp_ui_deliver_refusal(mgr);
    mp_ui_keyboard_type(mgr);
    mp_ui_input_begin();
    mp_func_L39_006862D0__game(mgr);

    if (screen_log_on()) {
        log_screens(mgr);
    }
    if (mp_ui_context() == NULL) {
        return;
    }

    follow_screen();

    if (GREF(int32_t, mgr + MGR_POPUP) < 0) {
        grey_social();
    }

    hand_over_input(mgr);
    openrac_online.staging = !mp_ui_room_notice() && mp_ui_room_open(mgr);

    if (screen_log_on()) {
        mark_menu_log(mgr);
    }
}

void mp_func_L39_006862D0(gaddr mgr) {
    /* A match that starts closes the box over its staging room, as Triangle would, before the map
     * takes its place in memory. */
    if (mp_ui_room_notice() && rac3_room_phase() != RAC3_ROOM_STAGING
        && GREF(int32_t, mgr + MGR_POPUP) >= 0
        && GREF(int32_t, mgr + MGR_REQUESTS) == MGR_NO_REQUEST) {
        GREF(int32_t, mgr + MGR_REQUESTS) = MGR_BACK;
    }

    /* From the choice of two players on, the second keeps a controller of their own. */
    if (rac3_front_shown() && mp_net_local_players() == 2) {
        rac3_local_players_want(2);
    }

    gaddr screen;

    /* Local Play's staging room waits for a second player to press a button of their own. */
    if (rac3_mp_ui_screen(&screen) == SCREEN_LOCAL_STAGING) {
        rac3_local_players_want(2);
    }

    update_screens(mgr);
    mp_ui_show_notices(mgr);
    rac3_front_update(mgr);
}

/* The 2D pass (func_L39_005D69C0, frontbin's func_003B3158). */
int mp_func_L39_005D69C0(int a0) {
    /* The port's menus and the maps have nothing for a bot to look at. */
    if (mp_bot() && (rac3_front_draw() || openrac_game_loaded_overlay() != MENU_PROGRAM)) {
        return 0;
    }

    if (rac3_front_shown()) {
        const int backdrop = mp_ui_draw_backdrop(a0);

        rac3_front_draw();

        return backdrop;
    }
    if (rac3_front_draw()) {
        return 0;
    }

    const int result = mp_ui_draw_elements(a0);

    mp_ui_keyboard_draw(GREF(gaddr, SCREEN_MANAGER));

    return result;
}
