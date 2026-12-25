/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the port and a server have to say in level 39's menus: notices wait in a queue and are
 * shown one at a time in the game's own message box, and a locked server's password is asked for on
 * its on-screen keyboard. While the online front end is up it shows both in their place
 * (mp_front_drive.c wraps the two calls).
 *
 * The box is mp_menu_message_box (func_L39_006872E8, L39_00686768.c). It puts the text into the
 * manager's box (menus[11], made by func_L39_00698C28), shows a button for each bit and runs the
 * manager until the player answers. The game raises its server messages at the top of the manager's
 * update (func_L39_006862D0): with no popup up and never over the staging room, with OK alone and
 * the tall layout; its errors take the small one. The port's are shown the same way, after the
 * update, so the Cross that closes a box is not read again by the screen under it. */
#include <stdio.h>
#include <string.h>

#include "mp/game_protos.h"
#include "mp_filters.h"
#include "mp_front.h"
#include "mp_log.h"
#include "mp_net_internal.h"
#include "mp_notice.h"
#include "mp_room.h"
#include "mp_ui_parts.h"
#include "mpui/words.h"

/* The manager's message box (menus[11]), 0 before the lobby makes it, and its keyboard
 * (menus[19]). */
#define MGR_MESSAGE_BOX 0x90u
#define MGR_KEYBOARD 0xB0u

/* The lobby context's byte that is 1 while a Medius call is waited for, and when the wait began
 * (seen in game code: func_L39_006D8AD8). */
#define CONTEXT_WAITS 1u
#define CONTEXT_WAIT_START 8u

/* The game's texts: "Request sent." and the title of the room password's keyboard
 * (func_L39_006A3AB0). */
#define TEXT_REQUEST_SENT 0x1720
#define TEXT_PASSWORD 0x1183

/* The most characters the game's password keyboard takes, its end included. */
#define PASSWORD_KEYS 0x11

#define BOX_TEXT_BYTES 0x400u /* the size of the game's own server message buffer */
#define QUEUE_MAX 6
#define SHORT_TEXT 96 /* a longer text takes the tall layout */

/* A notice that waits. */
typedef struct notice {
    int network;    /* 1: from a server; dropped with its session, waits outside staging */
    int game_text;  /* the number of the game's own text, 0 none */
    char text[512]; /* the notice, or a line under the game's text */
    int kind;       /* an operator's notice: NOTICE_* */
    char action[NOTICE_ACTION_KEY + 1]; /* its server key, sent on YES; "" none */
} notice;

static notice g_notices[QUEUE_MAX];
static int g_notice_count;
static int g_in_room;    /* 1 while a box is open over the staging room */
static int g_refused;    /* 1 while the game has yet to learn that the room refused something */
static gaddr g_box_text; /* the box's text in game memory */

/* ---- The queue ---- */

/* Queues `text`, or the game's text `game_text` with `text` under it. The same notice is not queued
 * twice, and a full queue drops the oldest. Returns the notice that waits. */
static notice* queue_notice(int network, int game_text, const char* text) {
    char printable[sizeof g_notices[0].text] = "";

    if (text != NULL) {
        mp_ui_printable(text, printable, sizeof printable);
    }

    /* An operator's question is asked each time it is sent. */
    for (int i = 0; i < g_notice_count; i++) {
        if (g_notices[i].game_text == game_text && !strcmp(g_notices[i].text, printable)
            && !g_notices[i].action[0]) {
            return &g_notices[i];
        }
    }

    if (g_notice_count == QUEUE_MAX) {
        memmove(g_notices, g_notices + 1, sizeof g_notices[0] * (QUEUE_MAX - 1));
        g_notice_count--;
    }

    int at = g_notice_count++;

    /* What the player asked for in the staging room is shown there, before a server's notices that
     * may wait until the room is left. */
    if (!network && mp_ui_in_room()) {
        while (at > 0 && g_notices[at - 1].network) {
            g_notices[at] = g_notices[at - 1];
            --at;
        }
    }

    notice* queued = &g_notices[at];

    memset(queued, 0, sizeof *queued);
    queued->network = network;
    queued->game_text = game_text;
    snprintf(queued->text, sizeof queued->text, "%s", printable);

    return queued;
}

void mp_ui_drop_notices(void) {
    int kept = 0;

    for (int i = 0; i < g_notice_count; i++) {
        if (!g_notices[i].network) {
            g_notices[kept++] = g_notices[i];
        }
    }

    g_notice_count = kept;
    g_refused = 0;
}

int rac3_mp_ui_message_waits(void) {
    return g_notice_count > 0;
}

/* ---- What the online play says ---- */

void rac3_mp_ui_notice(const char* text) {
    mp_ui_sync();
    queue_notice(1, 0, openrac_say(text));
}

void rac3_mp_ui_server_notice(const char* text, int kind, const char* action) {
    mp_ui_sync();

    notice* queued = queue_notice(1, 0, text);

    queued->kind = kind;
    snprintf(queued->action, sizeof queued->action, "%s", action ? action : "");
}

void rac3_mp_ui_game_notice(int text) {
    mp_ui_sync();
    queue_notice(1, text, NULL);
}

void rac3_mp_ui_game_notice_detail(int text, const char* detail) {
    mp_ui_sync();
    queue_notice(1, text, detail != NULL ? openrac_say(detail) : NULL);
}

void rac3_mp_ui_action_result(int accepted) {
    mp_ui_sync();

    /* func_L39_006C1730 answers a player's request with "Request sent." */
    if (accepted) {
        queue_notice(0, TEXT_REQUEST_SENT, NULL);
    } else {
        g_refused = 1;
    }
}

void rac3_mp_ui_join_error(int message) {
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

    if (context == 0) {
        return;
    }

    GREF(int32_t, context + CONTEXT_ERROR) = message;

    /* The game shows the first error it finds, so an earlier one stays. */
    if (!GREF(int32_t, context + CONTEXT_FIRST_ERROR)) {
        GREF(int32_t, context + CONTEXT_FIRST_ERROR) = message;
    }
}

void mp_ui_deliver_refusal(gaddr mgr) {
    if (!g_refused || GREF(int32_t, mgr + MGR_POPUP) >= 0) {
        return;
    }

    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

    if (context && !GREF(int32_t, context + CONTEXT_FIRST_ERROR)) {
        GREF(int32_t, context + CONTEXT_FIRST_ERROR) = 1;
        g_refused = 0;
    }
}

/* ---- A server's rules ---- */

void rac3_mp_ui_hold_wait(int held) {
    static uint32_t last; /* the game's time at the last call, 0 while nothing is held */
    const gaddr context = openrac_game_loaded_overlay() == 39 ? GREF(gaddr, LOBBY_CONTEXT) : 0;

    if (!held || context == 0) {
        last = 0;
        return;
    }

    /* The time spent reading does not count for the Medius call the game waits for. */
    const uint32_t now = (uint32_t)mp_func_L39_0067CEA0();

    if (last != 0 && GREF(uint8_t, context + CONTEXT_WAITS)) {
        GREF(uint32_t, context + CONTEXT_WAIT_START) += now - last;
    }

    last = now;
}

/* ---- A locked server ---- */

/* Asks with the text and the masked keyboard of a room's password (func_L39_006A3AB0). The keyboard
 * runs the menus until the player is done, in which time the server may go. */
void rac3_mp_ui_channel_password(void) {
    static gaddr entry;
    static int active;
    const gaddr mgr = GREF(gaddr, SCREEN_MANAGER);

    if (active || g_in_room || !mgr || GREF(int32_t, mgr + MGR_POPUP) >= 0
        || !GREF(gaddr, mgr + MGR_KEYBOARD)) {
        return;
    }

    const unsigned token = mp_filters_keyboard_begin();

    if (!token) {
        return;
    }

    active = 1;

    if (!entry) {
        entry = openrac_guest_static(MP_PASSWORD_BYTES + 1);
    }

    memset(G(entry), 0, MP_PASSWORD_BYTES + 1);

    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);
    const uint32_t start = context ? GREF(uint32_t, context + CONTEXT_WAIT_START) : 0;
    const uint32_t before = (uint32_t)mp_func_L39_0067CEA0();

    mp_func_L39_00687450(
        (int)mgr, mp_func_L39_0059A970(TEXT_PASSWORD), (int)entry, 0, PASSWORD_KEYS, 1, 0
    );

    /* The time spent typing does not count for the Medius call the game waits for. */
    if (start && context == GREF(gaddr, LOBBY_CONTEXT) && GREF(uint8_t, context + CONTEXT_WAITS)
        && start == GREF(uint32_t, context + CONTEXT_WAIT_START)) {
        GREF(uint32_t, context + CONTEXT_WAIT_START) += (uint32_t)mp_func_L39_0067CEA0() - before;
    }

    mp_filters_keyboard_end(token, (const char*)G(entry));
    memset(G(entry), 0, MP_PASSWORD_BYTES + 1);
    active = 0;
}

/* ---- The box ---- */

/* Shows `text` and, under it, `second` (addresses, 0 none) in the game's message box with
 * `buttons`. Returns the bit of the button pressed. */
static int message_box(gaddr mgr, gaddr text, gaddr second, int buttons, int tall) {
    /* The game's own heights for a server message and for an error. */
    const float height = tall ? 1.6f : 0.6f;

    /* The two discs' code takes the height at different places. */
#ifdef RAC3_PAL
    return mp_func_L39_006872E8(mgr, text, second, buttons, height, tall != 0);
#else
    return mp_func_L39_006872E8((int)mgr, (int)text, (int)second, buttons, tall != 0, height);
#endif
}

/* Shows `shown` until the player answers it, and sends the action of a question answered YES. */
static void show_notice(gaddr mgr, const notice* shown) {
    if (g_box_text == 0) {
        g_box_text = openrac_guest_static(BOX_TEXT_BYTES);
    }

    snprintf((char*)G(g_box_text), BOX_TEXT_BYTES, "%s", shown->text);

    if (shown->game_text) {
        message_box(
            mgr,
            (gaddr)mp_func_L39_0059A970(shown->game_text),
            shown->text[0] ? g_box_text : 0,
            BOX_OK,
            0
        );
        return;
    }

    const int tall = shown->network
                     && (strlen(shown->text) > SHORT_TEXT || shown->kind == NOTICE_WARNING
                         || shown->kind == NOTICE_MAINTENANCE);
    const int pressed =
        message_box(mgr, g_box_text, 0, shown->action[0] ? BOX_YES | BOX_NO : BOX_OK, tall);

    if (!shown->action[0]) {
        return;
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui notice action=%s choice=%s\n",
            shown->action,
            pressed == BOX_YES ? "yes" : "no"
        );
    }
    if (pressed == BOX_YES) {
        rac3_mp_net_ui_action(shown->action, 0, NULL);
    }
}

/* Returns whether the lobby could open a box of its own now: it has made its box, no popup is up
 * and no screen is about to change. */
static int box_ready(gaddr mgr) {
    if (mgr == 0 || mgr != GREF(gaddr, SCREEN_MANAGER) || GREF(int32_t, mgr + MGR_POPUP) >= 0
        || GREF(gaddr, mgr + MGR_MESSAGE_BOX) == 0) {
        return 0;
    }

    for (gaddr n = 0; n < 3u; n++) {
        if (GREF(int32_t, mgr + MGR_REQUESTS + 4u * n) != MGR_NO_REQUEST) {
            return 0;
        }
    }

    return 1;
}

int mp_ui_room_notice(void) {
    return g_in_room;
}

void mp_ui_show_notices(gaddr mgr) {
    /* A box runs the manager's update, and so comes here again, until it is closed. */
    if (g_in_room || rac3_front_busy()) {
        return;
    }

    const int front = rac3_front_shown();
    const int microphone = openrac_online.hud.permission == 1 && !g_notice_count;
    const int locked = mp_filters_prompt() != 0;

    if ((!g_notice_count && !microphone && !locked) || !box_ready(mgr)) {
        return;
    }

    gaddr screen = 0;
    const int id = rac3_mp_ui_screen(&screen);

    if (microphone) {
        if (!mp_ui_interactive(mgr)
            || (id != SCREEN_HUB && id != SCREEN_CITY && id != SCREEN_CLAN_LOBBY
                && !mp_ui_room_open(mgr))) {
            return;
        }

        openrac_online.hud.permission = 2;
        queue_notice(
            0,
            0,
            openrac_say(
                "Microphone access denied. Please allow microphone access in your system "
                "settings to talk."
            )
        );
    }

    /* The game's own staging room shows no server's notice, and none is shown once a match starts. */
    if (id < 0
        || (id == SCREEN_STAGING
            && ((!front && g_notices[0].network) || rac3_room_phase() != RAC3_ROOM_STAGING))) {
        return;
    }
    if (locked) {
        if (front) {
            rac3_front_unlock(mgr);
        } else {
            rac3_mp_ui_channel_password();
        }
        return;
    }

    /* It leaves the queue first, as its box comes here again. */
    const notice shown = g_notices[0];

    memmove(g_notices, g_notices + 1, sizeof g_notices[0] * (size_t)(--g_notice_count));

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: ui box screen=%d game_text=0x%X text=%s\n",
            id,
            (unsigned)shown.game_text,
            shown.text
        );
    }

    g_in_room = id == SCREEN_STAGING;
    show_notice(mgr, &shown);
    g_in_room = 0;
}
