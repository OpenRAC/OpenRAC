/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the player chooses in the online front end, carried out on the real server and in level 39's
 * lobby. The front end is drawn inside the game's frame, where nothing may wait for a server, so
 * its commands are kept until the screen manager's next update (rac3_front_update). Joining and
 * hosting then draw frames of their own until the server answers.
 *
 * The game's message box and keyboard still open under the front end, unseen, so that the lobby's
 * own waiting works as it always did: the front end shows their text and presses their button. */
#include "mp_admin.h"
#include "mp_bot.h"
#include "mp_connection.h"
#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_local.h"
#include "mp_front_parts.h"
#include "mp_match.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_rules.h"
#include "mp_servers.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/social.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))

/* ---- The game's memory ---- */

#define POPUP_BOX 11
#define JOIN_RESULT (NET_BLOCK + 0x634u) /* the host's answer, one of `join_answer` */
#define NET_SECOND_SEAT (NET_BLOCK + 0xAAu)

/* The host's answers to a join that say why not (seen in game code: net_handle_join_request). */
enum join_answer {
    JOIN_FULL = 1,
    JOIN_REFUSED,
    JOIN_RESERVED, /* no seat but reserved ones */
    JOIN_STARTED,
    JOIN_TEAM_FULL
};

#define TEXT_GAME_FULL 0x12F5
#define TEXT_NO_SEATS 0x12F6
#define TEXT_WRONG_PASSWORD 0x18C3
#define TEXT_NO_CONNECTION 0x1FCF

/* The lobby's sounds of a message that opens and closes (func_L39_00687268 plays them itself). */
#define SOUND_REFUSED 5

/* How long the front end waits, and how often it asks, in milliseconds. */
#define SERVER_WAIT_MS 20000
#define FOLLOW_WAIT_MS 20000
#define AGAIN_WAIT_MS 10000
#define GAMES_EVERY_MS 5000
#define PEOPLE_EVERY_MS 10000
#define PROFILE_RENEWED_MS 1500

static int g_shown; /* the front end is up */

/* ---- Messages ---- */

/* A question of the game's that waits for the player: its box or keyboard is open underneath. */
typedef struct {
    uint32_t id;
    int popup;   /* the screen underneath */
    int buttons; /* the box's */
    int done, answer;
    gaddr buffer; /* the keyboard's text */
    int size;
    openrac_front_notice notice;
} question;

#define QUESTIONS 4

static question g_questions[QUESTIONS];
static int g_question_count;
static uint32_t g_notice_id;
static openrac_front_notice g_message;  /* the front end's own */
static openrac_front_notice g_password; /* asks for a locked server's */
static int32_t g_password_session;

/* Makes a notice. Its texts are English, shown in the game's language; one that is already the
 * player's stays as it is. */
static openrac_front_notice notice_of(
    int kind, const char* title, const char* text, const char* accept, const char* cancel
) {
    openrac_front_notice notice = {.id = ++g_notice_id, .kind = kind};

    rac3_front_copy(notice.title, sizeof notice.title, openrac_say(title));
    rac3_front_copy(notice.text, sizeof notice.text, openrac_say(text));
    rac3_front_copy(notice.accept, sizeof notice.accept, openrac_say(accept));
    rac3_front_copy(notice.cancel, sizeof notice.cancel, openrac_say(cancel));

    return notice;
}

/* Shows a message with one button, in place of the last one. */
static void say(int kind, const char* title, const char* text) {
    g_message = notice_of(kind, title, text, "OK", "");
}

void rac3_front_tell(const char* title, const char* text) {
    say(OPENRAC_FRONT_NOTICE_INFO, title, text);
}

/* Copies the text at `text` in UTF-8, its line marks as lines. The game's own texts are in its
 * memory; a server's message is in the port's part (mp_ui_notices.c). */
static void append_guest(char* out, size_t size, gaddr text) {
    enum {
        MOST = sizeof((openrac_front_notice*)NULL)->text - 1
    };

    static gaddr buffer;
    size_t used = strlen(out);
    const int known = text < GUEST_RAM_SIZE || text - GUEST_PORT < GUEST_PORT_SIZE;

    if (text == 0 || !known || GREF(uint8_t, text) == 0) {
        return;
    }
    if (buffer == 0) {
        buffer = openrac_guest_static(3 * (MOST + 1));
    }

    mp_func_L39_005958A0((int)buffer, (int)text, MOST);

    if (used > 0 && used + 1 < size) {
        out[used++] = '\n';
    }

    for (const char* read = (const char*)G(buffer); *read != 0 && used + 1 < size; read++) {
        if ((unsigned char)*read >= 0x20) {
            out[used++] = *read;
        } else if (*read == 1) {
            out[used++] = '\n';
        }
    }

    out[used] = 0;
}

static question* open_question(int popup) {
    if (!g_shown || g_question_count == QUESTIONS) {
        return NULL;
    }

    question* asked = &g_questions[g_question_count++];

    memset(asked, 0, sizeof *asked);
    asked->popup = popup;

    return asked;
}

/* Returns the top question once it is answered and its screen is up, to be closed. */
static question* answered_question(gaddr mgr) {
    question* top = g_question_count > 0 ? &g_questions[g_question_count - 1] : NULL;
    const int popup = GREF(int32_t, mgr + MGR_POPUP);

    return top != NULL && top->done && popup >= 0
                   && GREF(int32_t, mgr + MGR_IDS + 4u * (gaddr)popup) == top->popup
                   && GREF(int32_t, mgr + MGR_REQUESTS) == MGR_NO_REQUEST
               ? top
               : NULL;
}

/* The lobby's message box (func_L39_006872E8). Returns the bit of the button pressed. */
int mp_func_L39_006872E8(gaddr mgr, gaddr text, gaddr second, int buttons, float height, int tall) {
    static const struct {
        int bit;
        const char* label;
    } ACCEPT[] = {{BOX_YES, "YES"}, {BOX_OK, "OK"}, {BOX_RETRY, "RETRY"}},
      CANCEL[] = {{BOX_NO, "NO"}, {BOX_CANCEL, "CANCEL"}, {BOX_DISCONNECT, "DISCONNECT"}};

    question* asked = open_question(POPUP_BOX);

    if (asked == NULL) {
        return mp_func_L39_006872E8__game(mgr, text, second, buttons, height, tall);
    }

    const int asks = (buttons & (BOX_YES | BOX_RETRY)) != 0;
    const char* accept = "";
    const char* cancel = "";

    for (int n = COUNT(ACCEPT) - 1; n >= 0; n--) {
        accept = buttons & ACCEPT[n].bit ? ACCEPT[n].label : accept;
        cancel = buttons & CANCEL[n].bit ? CANCEL[n].label : cancel;
    }

    asked->buttons = buttons;
    asked->notice = notice_of(
        asks                     ? OPENRAC_FRONT_NOTICE_QUESTION
        : accept[0] || cancel[0] ? OPENRAC_FRONT_NOTICE_INFO
                                 : OPENRAC_FRONT_NOTICE_BUSY,
        asks                     ? "PLEASE CONFIRM"
        : accept[0] || cancel[0] ? "MESSAGE"
                                 : "PLEASE WAIT",
        "",
        accept,
        cancel
    );
    append_guest(asked->notice.text, sizeof asked->notice.text, text);
    append_guest(asked->notice.text, sizeof asked->notice.text, second);

    int pressed = mp_func_L39_006872E8__game(mgr, text, second, buttons, height, tall);

    if (asked->done) {
        pressed = 0;

        for (int n = COUNT(ACCEPT) - 1; n >= 0; n--) {
            const int bit = asked->answer ? ACCEPT[n].bit : CANCEL[n].bit;
            pressed = buttons & bit ? bit : pressed;
        }
    }

    g_question_count--;

    return pressed;
}

/* The lobby's on-screen keyboard (func_L39_00687450), which edits `buffer` in place. */
int mp_func_L39_00687450(
    gaddr mgr, int title, int buffer, int unused, int size, int layout, int card
) {
    question* asked = open_question(SCREEN_KEYBOARD);

    if (asked != NULL) {
        asked->buffer = (gaddr)buffer;
        asked->size = size;
        asked->notice = notice_of(OPENRAC_FRONT_NOTICE_PASSWORD, "", "", "OK", "CANCEL");
        append_guest(asked->notice.title, sizeof asked->notice.title, (gaddr)title);
    }

    const int result = mp_func_L39_00687450__game(mgr, title, buffer, unused, size, layout, card);

    if (asked != NULL) {
        g_question_count--;
    }

    return result;
}

/* ---- What takes time ---- */

/* The one thing the player waits for. */
enum wait_kind {
    WAIT_NONE,
    WAIT_CALL,   /* a call to the game that draws frames until it ends */
    WAIT_SERVER, /* the way into another server */
    WAIT_QUICK,  /* Quick Match; the menu shows it, so no message does */
    WAIT_PARTY,  /* an invitation's or a friend's game */
    WAIT_FOLLOW, /* the server is up: the game there is looked for */
    WAIT_AGAIN   /* the host opens the room again after a match */
};

static struct {
    enum wait_kind kind;
    int64_t until;
    openrac_front_notice notice;
    int server;      /* the lobby's index of it */
    char code[8];    /* the game to look for there, or */
    char friend[65]; /* the friend in it */
} g_wait;

static int g_working;   /* a command is being carried out */
static int g_cancelled; /* the player gave the call up */
static int g_leaving;   /* on the way out of the online menus */
static int64_t g_games_asked, g_people_asked, g_profile_next;
static int g_profile_renewed = 1; /* the last reading of the profile was the second of two */

/* Starts to wait: `ms` from now it is given up. */
static void wait_for(enum wait_kind kind, int64_t ms, const char* title, const char* text) {
    g_wait.kind = kind;
    g_wait.until = mp_net_host_ms() + ms;
    g_wait.notice = notice_of(OPENRAC_FRONT_NOTICE_BUSY, title, text, "", "CANCEL");
}

static void stop_waiting(void) {
    memset(&g_wait, 0, sizeof g_wait);
}

int rac3_front_waits(void) {
    return g_wait.kind != WAIT_NONE;
}

/* Ends what the player waits for, at once: a call that draws frames sees it in the next. */
static void cancel(void) {
    switch (g_wait.kind) {
        case WAIT_CALL:
            g_cancelled = 1;
            if (lobby.join_waiting) {
                mp_net_lobby_reply_join(M_GAME_NOT_FOUND, get32(lobby.join_req + 0x28));
            } else if (lobby.create_waiting) {
                mp_net_lobby_reply_create_failed();
            }
            break;
        case WAIT_QUICK:
        case WAIT_PARTY:
            mp_match_cancel();
            stop_waiting();
            break;
        default:
            stop_waiting();
            break;
    }
}

/* ---- Into and out of a game ---- */

static gaddr manager(void) {
    return GREF(gaddr, SCREEN_MANAGER);
}

static void go_to(int screen) {
    GREF(int32_t, manager() + MGR_REQUESTS) = screen;
}

/* Forgets the lobby's last error, so its own check does not show it again. */
static void clear_errors(void) {
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

    GREF(int32_t, context + CONTEXT_ERROR) = 0;
    GREF(int32_t, context + CONTEXT_FIRST_ERROR) = 0;
}

static void begin_call(const char* title, const char* text) {
    g_cancelled = 0;
    wait_for(WAIT_CALL, 0, title, text);
}

/* Ends a call; a refused one says `reason`, unless the server has said why or the player gave it
 * up. */
static void end_call(int done, const char* reason, const char* title) {
    stop_waiting();

    if (mp_net_log()) {
        const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

        rac3_mp_log(
            "[info] rac3: online: %s %s, error %d\n",
            title,
            done ? "done" : "refused",
            GREF(int32_t, context + CONTEXT_FIRST_ERROR)
        );
    }

    clear_errors();

    if (!done && !g_cancelled && !rac3_mp_ui_message_waits()) {
        say(OPENRAC_FRONT_NOTICE_ERROR, title, reason);
    }
}

/* Returns 1 when each player on this console has something to play with, and says so when not. */
static int players_ready(const char* title) {
    /* In the room the game has given the pads out; before it the port knows what is there. */
    const int ready = room.in ? rac3_mp_ui_pads_ready()
                              : rac3_front_seats() == 1 || openrac_game_player_input(1, NULL, 0);

    /* The player hears what is missing. */
    if (!ready) {
        rac3_front_tell(title, "Connect a second controller.");
    }

    return ready;
}

/* Counts one player on this console again once there is no game, as the lobby's own way out of the
 * staging room does. Local Play and the next game start from it. */
static void forget_second_player(void) {
    const gaddr count = GREF(gaddr, LOCAL_PLAYERS);

    /* A game that is open, on the way or being taken up again keeps its players, and so does local
     * play. */
    if (GREF(int32_t, NET_LOCAL_PLAY) != 0 || room.in || lobby.join_waiting || lobby.create_waiting
        || mp_resume_active() || count == 0) {
        return;
    }

    GREF(uint8_t, NET_SECOND_SEAT) = 0;
    GREF(int32_t, count) = 1;
}

/* Writes why the host did not let this console in to `out`. */
static void join_refusal(char* out, size_t size, int answer, int locked) {
    /* The game has texts for the full rooms alone. */
    switch (answer) {
        case JOIN_FULL:
            rac3_front_text(out, size, TEXT_GAME_FULL);
            break;
        case JOIN_RESERVED:
            rac3_front_text(out, size, TEXT_NO_SEATS);
            break;
        case JOIN_REFUSED:
            rac3_front_copy(out, size, "The host did not let you in. Try again in a moment.");
            break;
        case JOIN_STARTED:
            rac3_front_copy(out, size, "Match already started.");
            break;
        case JOIN_TEAM_FULL:
            rac3_front_copy(out, size, "There is no free place in the teams.");
            break;
        default:
            /* No answer: the password was wrong, or the host did not hear. */
            rac3_front_text(out, size, locked ? TEXT_WRONG_PASSWORD : TEXT_NO_CONNECTION);
            break;
    }
}

/* Joins the game with world id `world` (func_L39_006D34D8) and opens its staging room. */
static void join(int32_t world, const char* password) {
    static gaddr secret;
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);
    const listed_game* game = mp_match_game(world);
    /* The server has let this console in already, with the players it named then. */
    const int admitted = game != NULL;

    for (int n = 0; game == NULL && n < lobby.games_count; n++) {
        game = lobby.games[n].world == world ? &lobby.games[n] : NULL;
    }

    if (game == NULL || context == 0) {
        say(OPENRAC_FRONT_NOTICE_ERROR, "JOIN GAME", "This game is no longer open.");
        return;
    }

    const int seats = admitted ? mp_net_admitted_players() : rac3_front_seats();

    const int custom = seats > 1 && game->policy.custom != 0;

    /* Two of PAL's maps cannot be shared, nor can a server's own map. */
    if (custom || seats > mp_net_map_seats(mp_net_advert_map(&game->ad))) {
        /* An invitation names no map before the server lets this console in. */
        if (admitted) {
            mp_net_party_leave();
        }

        stop_waiting();
        say(OPENRAC_FRONT_NOTICE_ERROR,
            "JOIN GAME",
            custom ? "Custom maps are for one player on each console."
                   : "Two players cannot share the screen on this map.");
        return;
    }
    /* An admitted console goes on to the room, whose READY asks for the controller. */
    if (!admitted && !players_ready("JOIN GAME")) {
        stop_waiting();
        return;
    }
    if (secret == 0) {
        secret = openrac_guest_static(MP_PASSWORD_BYTES + 1);
    }

    const int host_type = game->ad.host_type;
    const int locked = (game->policy.flags & MP_LOCKED) != 0;
    char text[128];

    openrac_say_with(
        text, sizeof text, "Joining {0}'s game...", (const char* const[]){game->host, NULL}
    );
    begin_call("JOIN GAME", text);
    snprintf((char*)G(secret), MP_PASSWORD_BYTES + 1, "%s", password);
    GREF(uint8_t, NET_SECOND_SEAT) = seats == 2;
    GREF(int32_t, JOIN_RESULT) = 0;
    clear_errors();

    const int in = mp_func_L39_006D34D8(
        GREF(gaddr, context + CONTEXT_GAME), world, secret, seats, 0, host_type
    );
    char reason[160];

    memset(G(secret), 0, MP_PASSWORD_BYTES + 1);
    join_refusal(reason, sizeof reason, GREF(int32_t, JOIN_RESULT), locked);
    end_call(in, reason, "JOIN GAME");

    if (in) {
        go_to(SCREEN_STAGING);
    } else {
        forget_second_player();
    }
}

/* Hosts the game the player made and opens its staging room. */
static void create(void) {
    /* A game that Quick Match opens comes here too. */
    if (!players_ready("CREATE GAME")) {
        stop_waiting();
        return;
    }

    begin_call("CREATE GAME", "Opening your game...");

    const int in = rac3_front_create();
    char reason[160];

    rac3_front_text(reason, sizeof reason, TEXT_CREATE_GAME_FAILED);
    end_call(in, reason, "CREATE GAME");

    if (in) {
        go_to(SCREEN_STAGING);
    } else {
        forget_second_player();
    }
}

/* Leaves the staging room or the results for the menus. */
static void leave_game(void) {
    gaddr screen = 0;

    switch (rac3_mp_ui_screen(&screen)) {
        case SCREEN_STAGING:
            mp_func_L39_006C3778(screen, 1, 0, -1);
            break;
        case SCREEN_RESULTS:
            mp_func_L39_006A7928();
            break;
        default:
            break;
    }
}

/* From the results back to the staging of the same room, which the host opens again for all. */
static void play_again(void) {
    if (!room.in) {
        stop_waiting();
        say(OPENRAC_FRONT_NOTICE_ERROR,
            "PLAY AGAIN",
            "This game is closed. You can open a new one.");
    } else if (rac3_room_reopen()) {
        stop_waiting();
        go_to(SCREEN_STAGING);
    } else if (g_wait.kind != WAIT_AGAIN) {
        wait_for(WAIT_AGAIN, AGAIN_WAIT_MS, "PLAY AGAIN", "Opening the game again...");
    }
}

/* ---- Other servers ---- */

/* Goes to the server in row `n` of the browser. Returns 0 when the player cannot. */
static int enter_server(int n) {
    int count;
    const mp_server_row* rows = mp_servers(&count);

    if (n < 0 || n >= count) {
        say(OPENRAC_FRONT_NOTICE_ERROR, "SERVERS", "This server is no longer listed.");
        return 0;
    }

    char text[192];

    openrac_say_with(
        text, sizeof text, "Connecting to {0}...", (const char* const[]){rows[n].name, NULL}
    );

    if (!mp_net_city_enter(rows[n].index)) {
        say(OPENRAC_FRONT_NOTICE_ERROR, "SERVERS", "You cannot go to another server now.");
        return 0;
    }

    wait_for(WAIT_SERVER, SERVER_WAIT_MS, "SERVERS", text);
    /* The row's number may change while the player waits; its place in the game's list does not. */
    g_wait.server = mp_net_city_slot(rows[n].index);

    return 1;
}

/* Adds the server at `address`, unless it is listed. Returns its row, or -1 when it cannot be. */
static int add_server(const char* address, const char* title) {
    const int added = mp_servers_add(address);

    if (added == SERVER_BAD_ADDRESS) {
        say(OPENRAC_FRONT_NOTICE_ERROR,
            title,
            "This is not a server's address. Write it like play.example.org or "
            "play.example.org:7770.");
    } else if (added == SERVER_LIST_FULL) {
        say(OPENRAC_FRONT_NOTICE_ERROR,
            title,
            "Your list of servers is full. Remove one you added first.");
    }

    return added < 0 ? -1 : added;
}

/* Goes to the server at `address`, then into the game `code` or the one `hex` plays. A server that
 * is new here joins the list, and the way in shows its rules. */
static void follow(const char* address, const char* code, const char* hex) {
    int found = mp_servers_find(address);

    if (found < 0) {
        found = add_server(address, "JOIN GAME");
    }

    if (found < 0) {
        return;
    }

    if (found == net_login.region && srv.login == LOGIN_READY) {
        if (code[0] == 0 && hex[0] == 0) {
            return;
        }

        wait_for(WAIT_FOLLOW, FOLLOW_WAIT_MS, "JOIN GAME", "Looking for the game...");
    } else if (!enter_server(found)) {
        return;
    }

    rac3_front_copy(g_wait.code, sizeof g_wait.code, code);
    rac3_front_copy(g_wait.friend, sizeof g_wait.friend, hex);
}

/* Writes where this player is, for an invitation: "host:port CODE". */
static int own_address(char* out, size_t size) {
    int count;
    const mp_server_row* rows = mp_servers(&count);

    const int region = net_login.region;

    if (region < 0 || region >= count) {
        return 0;
    }

    char address[MP_ADDRESS_BYTES];

    mp_net_address(address, rows[region].host, rows[region].port);
    snprintf(out, size, "%s%s%s", address, room.in ? " " : "", room.in ? room.code : "");

    return 1;
}

/* ---- Waiting ---- */

/* Asks the server for its games, at most every two seconds. */
static void ask_games(void) {
    const int64_t now = mp_net_host_ms();

    if (srv.login == LOGIN_READY && !room.in && now - g_games_asked >= LIST_MIN_MS) {
        g_games_asked = now;
        mp_net_request_list();
    }
}

/* Asks who is on the server and which game they are in. */
static void ask_people(int64_t every) {
    const int64_t now = mp_net_host_ms();

    if (srv.login == LOGIN_READY && now - g_people_asked >= every) {
        g_people_asked = now;
        mp_peers_ask(0);
    }
}

/* Reads friends, requests and the clan from the launcher. It answers at once from its own copy and
 * renews an old one from the hub only then, so every reading is followed by a second one shortly
 * after, which finds what the hub said. */
static void read_profile(int renewed) {
    openrac_social_refresh();
    g_profile_renewed = renewed;
    g_profile_next =
        mp_net_host_ms() + (renewed ? PEOPLE_EVERY_MS - PROFILE_RENEWED_MS : PROFILE_RENEWED_MS);
}

/* Takes the next step towards the game that is followed. */
static void look_for_game(void) {
    ask_games();
    ask_people(LIST_MIN_MS);

    const int32_t world = g_wait.code[0] != 0 ? mp_filters_code_world(g_wait.code) : 0;

    if (world != 0) {
        join(world, "");
        return;
    }

    int count, more;
    const mp_peer* peers = mp_peers(&count, &more);

    for (int n = 0; g_wait.friend[0] != 0 && n < count; n++) {
        if (strcmp(peers[n].key, g_wait.friend) == 0 && peers[n].game[0] != 0
            && mp_friend_join(peers[n].session)) {
            char text[128];

            openrac_say_with(
                text, sizeof text, "Joining {0}...", (const char* const[]){peers[n].name, NULL}
            );
            wait_for(WAIT_PARTY, FOLLOW_WAIT_MS, "JOIN GAME", text);
            return;
        }
    }
}

/* Follows what the player waits for, one step an update. */
static void tick_wait(void) {
    const mp_match_progress search = mp_match_state();

    if (g_wait.kind == WAIT_NONE) {
        return;
    }

    /* The time the player reads a server's rules is not the server's. */
    if (mp_rules_waiting()) {
        g_wait.until = mp_net_host_ms() + SERVER_WAIT_MS;
        return;
    }

    if (g_wait.kind != WAIT_QUICK && mp_net_host_ms() > g_wait.until) {
        const enum wait_kind kind = g_wait.kind;

        cancel();
        say(OPENRAC_FRONT_NOTICE_ERROR,
            kind == WAIT_SERVER  ? "SERVERS"
            : kind == WAIT_AGAIN ? "PLAY AGAIN"
                                 : "JOIN GAME",
            kind == WAIT_SERVER  ? "The server did not answer."
            : kind == WAIT_AGAIN ? "The host did not answer. You can leave and open a new game."
                                 : "The game could not be found.");
        return;
    }

    switch (g_wait.kind) {
        case WAIT_SERVER:
            /* The server's own refusal, or its password, is shown instead. */
            if (rac3_mp_ui_message_waits() || g_password.id != 0) {
                stop_waiting();
            } else if (srv.login == LOGIN_READY && net_login.region >= 0
                       && mp_net_city_slot(net_login.region) == g_wait.server && !srv.locked) {
                g_games_asked = g_people_asked = 0;
                ask_games();

                if (g_wait.code[0] != 0 || g_wait.friend[0] != 0) {
                    g_wait.kind = WAIT_FOLLOW;
                    g_wait.until = mp_net_host_ms() + FOLLOW_WAIT_MS;
                } else {
                    stop_waiting();
                }
            }
            break;
        case WAIT_QUICK:
        case WAIT_PARTY:
            if (search.step == MP_MATCH_READY) {
                join(search.world, "");
            } else if (search.step == MP_MATCH_NONE) {
                create();
            } else if (search.step == MP_MATCH_FAILED || search.step == MP_MATCH_IDLE) {
                stop_waiting();
                if (!rac3_mp_ui_message_waits()) {
                    say(OPENRAC_FRONT_NOTICE_ERROR,
                        "JOIN GAME",
                        "The game could not be joined. It may be full or closed.");
                }
            } else if (search.step == MP_MATCH_CANCELLED) {
                stop_waiting();
            }
            break;
        case WAIT_FOLLOW:
            look_for_game();
            break;
        case WAIT_AGAIN:
            play_again();
            break;
        default:
            break;
    }
}

/* ---- Invitations ---- */

/* An invitation the player accepted here, which the launcher then has as opened too. */
static char g_accepted[MP_ADDRESS_BYTES + 34];

/* Goes where the player asked in the launcher to go, once for each time they asked. */
static void tick_opened(void) {
    static unsigned taken;
    char asked[sizeof g_accepted];

    if (room.in || g_wait.kind != WAIT_NONE || mp_rules_waiting()) {
        return;
    }

    const mp_opened* opened = mp_filters_invitation();

    if (opened->serial == 0 || opened->serial == taken) {
        return;
    }

    taken = opened->serial;
    snprintf(asked, sizeof asked, "%s %s", opened->address, opened->code);

    if (strcmp(asked, g_accepted) == 0) {
        g_accepted[0] = 0;
        return;
    }

    follow(opened->address, opened->code, "");
}

/* The invitation on show, whichever way it came. */
static struct {
    uint32_t id;
    int kind;       /* 0 none, 1 this server's, 2 the launcher's to a game, 3 to a clan */
    uint64_t match; /* mp_inbox's id */
    char note[65];  /* the launcher's */
    char target[261], code[8];
} g_invitation;

/* Returns a nonzero number for the invitation `text`. */
static uint32_t invitation_id(const char* text) {
    uint32_t hash = 2166136261u;

    for (; *text != 0; text++) {
        hash = (hash ^ (unsigned char)*text) * 16777619u;
    }

    return hash != 0 ? hash : 1;
}

static void fill_invitation(openrac_front_state* state) {
    int count;
    const mp_invitation* inbox = mp_inbox(&count);
    const openrac_social_profile* profile = openrac_social_read();
    openrac_front_invitation* shown = &state->invitation;
    char text[72];

    memset(&g_invitation, 0, sizeof g_invitation);

    if (count > 0) {
        const mp_invitation* last = &inbox[count - 1];

        snprintf(text, sizeof text, "%llu", (unsigned long long)last->id);
        g_invitation.kind = 1;
        g_invitation.match = last->id;
        rac3_front_copy(shown->from, sizeof shown->from, last->from.name);
        snprintf(
            shown->text,
            sizeof shown->text,
            "%s, %s, %s",
            openrac_say(last->map),
            openrac_say(last->mode),
            last->seats
        );
        g_invitation.id = shown->id = invitation_id(text);
        return;
    }

    for (int n = 0; profile != NULL && n < profile->inbox_count; n++) {
        const openrac_social_note* note = &profile->inbox[n];

        if (note->kind == OPENRAC_SOCIAL_FRIEND) {
            continue;
        }

        const int clan = note->kind == OPENRAC_SOCIAL_CLAN;

        g_invitation.kind = clan ? 3 : 2;
        shown->clan = clan;
        rac3_front_copy(g_invitation.note, sizeof g_invitation.note, note->id);
        rac3_front_copy(g_invitation.target, sizeof g_invitation.target, note->target);
        rac3_front_copy(g_invitation.code, sizeof g_invitation.code, note->code);
        rac3_front_copy(shown->from, sizeof shown->from, note->from.name);
        openrac_say_with(
            shown->text,
            sizeof shown->text,
            clan ? "to the clan {0}" : "to a game on {0}",
            (const char* const[]){note->target, NULL}
        );
        g_invitation.id = shown->id = invitation_id(note->id);
        return;
    }
}

static void answer_invitation(uint32_t id, int accept) {
    if (id != g_invitation.id) {
        return;
    }

    switch (g_invitation.kind) {
        case 1:
            /* The invitation stays, for when the second player has a controller. */
            if (accept && !players_ready("JOIN GAME")) {
                break;
            }
            if (mp_invite_answer(g_invitation.match, accept) && accept) {
                wait_for(WAIT_PARTY, FOLLOW_WAIT_MS, "JOIN GAME", "Joining the game...");
            } else if (accept) {
                say(OPENRAC_FRONT_NOTICE_ERROR, "JOIN GAME", "This invitation is no longer open.");
            }
            break;
        case 2:
            if (accept) {
                /* The launcher then answers the server that the player was invited. */
                if (openrac_social_open(g_invitation.note)) {
                    snprintf(
                        g_accepted,
                        sizeof g_accepted,
                        "%s %s",
                        g_invitation.target,
                        g_invitation.code
                    );
                }

                follow(g_invitation.target, g_invitation.code, "");
            } else {
                openrac_social_decline(g_invitation.note);
            }
            break;
        case 3:
            if (!(accept ? openrac_social_accept(g_invitation.note)
                         : openrac_social_decline(g_invitation.note))) {
                say(OPENRAC_FRONT_NOTICE_ERROR,
                    "CLAN",
                    "The launcher did not take the answer. Try again.");
            }
            break;
        default:
            break;
    }
}

/* ---- People ---- */

/* Says so when something about a player was refused. */
static void check(int done, const char* title) {
    if (!done) {
        say(OPENRAC_FRONT_NOTICE_ERROR, title, "It was not taken. Try again in a moment.");
    }
}

/* Returns the launcher's note of a friend request from `hex`, "" for none. */
static const char* request_from(const char* hex) {
    const openrac_social_profile* profile = openrac_social_read();

    for (int n = 0; profile != NULL && n < profile->inbox_count; n++) {
        const openrac_social_note* note = &profile->inbox[n];

        if (note->kind == OPENRAC_SOCIAL_FRIEND && strcmp(note->from.key, hex) == 0) {
            return note->id;
        }
    }

    return "";
}

static void refresh_people(void) {
    mp_room_refresh();
    mp_filters_refresh_blocks();
}

static const struct openrac_chat_member* chat_member_of(int32_t session) {
    for (int n = 0; session != 0 && n < openrac_online.count; n++) {
        if (openrac_online.members[n].session == session) {
            return &openrac_online.members[n];
        }
    }

    return NULL;
}

static void set_mutes(const front_player* player, int kind, int on) {
    const struct openrac_chat_member* member = chat_member_of(player->session);

    if (kind == OPENRAC_FRONT_DO_MUTE_VOICE && player->hex[0] != 0) {
        const openrac_social_voice* voice = openrac_social_settings(player->hex);
        openrac_social_set_voice(player->hex, voice != NULL ? voice->volume : 100, on);
    }
    if (member == NULL) {
        return;
    }

    /* The game's own are switches: they are thrown only when they stand wrong. */
    if (kind == OPENRAC_FRONT_DO_MUTE_CHAT && openrac_online.mute != NULL
        && !!member->muted != on) {
        openrac_online.mute(member->session);
    } else if (kind == OPENRAC_FRONT_DO_MUTE_VOICE && openrac_online.voice_mute != NULL
               && member->voice == 2 && !!openrac_online.voice_mute(member, 0) != on) {
        openrac_online.voice_mute(member, 1);
    } else if (kind == OPENRAC_FRONT_DO_MUTE_PINGS && openrac_online.mute_ping != NULL
               && (int)(member->ping_muted & 1) != on) {
        openrac_online.mute_ping(member->session, 0);
    }
}

static void block(const front_player* player, int on) {
    int done = 0;

    if (player->hex[0] != 0) {
        done = on ? openrac_social_block(player->hex) : openrac_social_unblock(player->hex);
    }
    if (player->session != 0) {
        done |= mp_room_block(player->session, player->account, on);
    }

    refresh_people();
    check(done, on ? "BLOCK" : "UNBLOCK");
}

static void invite(const front_player* player) {
    char address[290];
    const int here = player->session != 0 && room.in && mp_invite(player->session);

    if (!here && player->hex[0] != 0 && own_address(address, sizeof address)) {
        check(openrac_social_invite(player->hex, address), "INVITE");
    } else if (!here) {
        check(0, "INVITE");
    }
}

static void join_person(const front_player* player) {
    const openrac_social_profile* profile = openrac_social_read();
    char text[128];

    /* The friend's game would hold a seat nobody can play in. */
    if (!players_ready("JOIN GAME")) {
        return;
    }
    if (player->session != 0 && mp_friend_join(player->session)) {
        openrac_say_with(
            text, sizeof text, "Joining {0}...", (const char* const[]){player->name, NULL}
        );
        wait_for(WAIT_PARTY, FOLLOW_WAIT_MS, "JOIN GAME", text);
        return;
    }

    for (int n = 0; profile != NULL && player->hex[0] != 0 && n < profile->friend_count; n++) {
        const openrac_social_friend* friend = &profile->friends[n];

        if (strcmp(friend->player.key, player->hex) == 0 && friend->server[0] != 0) {
            follow(friend->server, "", player->hex);
            return;
        }
    }

    openrac_say_with(
        text,
        sizeof text,
        "{0} is not in a game you can join.",
        (const char* const[]){player->name, NULL}
    );
    say(OPENRAC_FRONT_NOTICE_INFO, "JOIN GAME", text);
}

/* What an admin or the host does to a player. */
static void moderate(const front_player* player, int power, int minutes, const char* reason) {
    const int32_t session = player->session;
    int done = 0;

    switch (power) {
        case OPENRAC_FRONT_POWER_KICK:
            done = mp_admin_kick(session, minutes, reason) || mp_filters_kick(session) > 0;
            break;
        case OPENRAC_FRONT_POWER_MUTE_CHAT:
            done = mp_admin_chat(session, minutes, reason);
            break;
        case OPENRAC_FRONT_POWER_MUTE_VOICE:
            done = mp_admin_voice(session, minutes, reason);
            break;
        case OPENRAC_FRONT_POWER_BAN:
            done = mp_admin_ban(session, MP_BAN_KEY, minutes, reason);
            break;
        case OPENRAC_FRONT_POWER_RENAME:
            done = mp_admin_rename(session, minutes, reason);
            break;
        case OPENRAC_FRONT_POWER_TEAM:
            for (int slot = 0; slot < rac3_room_width() && !done; slot++) {
                const rac3_room_player* seat = rac3_room_player_at(slot);
                done = seat != NULL && seat->present && seat->session == session
                       && mp_admin_team(session, seat->team == 0, "Change team");
            }
            break;
        default:
            break;
    }

    check(done, "MODERATION");
}

/* The commands about one player. Returns 0 for any other. */
static int person_command(const openrac_front_command* command) {
    const front_player* player = rac3_front_player(command->key);
    const int on = command->value != 0;

    switch (command->kind) {
        case OPENRAC_FRONT_DO_ADD_FRIEND:
            check(
                openrac_social_add(
                    player != NULL && player->hex[0] != 0 ? player->hex : command->text
                ),
                "ADD FRIEND"
            );
            refresh_people();
            return 1;
        case OPENRAC_FRONT_DO_INVITE_CLAN:
            check(
                openrac_social_clan_invite(
                    player != NULL && player->hex[0] != 0 ? player->hex : command->text
                ),
                "INVITE TO CLAN"
            );
            return 1;
        case OPENRAC_FRONT_DO_WHISPER:
        case OPENRAC_FRONT_DO_INVITE:
        case OPENRAC_FRONT_DO_JOIN_PERSON:
        case OPENRAC_FRONT_DO_ANSWER_FRIEND:
        case OPENRAC_FRONT_DO_REMOVE_FRIEND:
        case OPENRAC_FRONT_DO_BLOCK:
        case OPENRAC_FRONT_DO_MUTE_CHAT:
        case OPENRAC_FRONT_DO_MUTE_VOICE:
        case OPENRAC_FRONT_DO_MUTE_PINGS:
        case OPENRAC_FRONT_DO_VOLUME:
        case OPENRAC_FRONT_DO_REPORT:
        case OPENRAC_FRONT_DO_ADMIN:
            break;
        default:
            return 0;
    }

    /* The player left while the card was open. */
    if (player == NULL) {
        say(OPENRAC_FRONT_NOTICE_INFO, "PLAYER", "This player is no longer here.");
        return 1;
    }

    switch (command->kind) {
        case OPENRAC_FRONT_DO_WHISPER:
            check(mp_whisper(player->session, command->text), "PRIVATE MESSAGE");
            break;
        case OPENRAC_FRONT_DO_INVITE:
            invite(player);
            break;
        case OPENRAC_FRONT_DO_JOIN_PERSON:
            join_person(player);
            break;
        case OPENRAC_FRONT_DO_ANSWER_FRIEND:
            check(
                on ? openrac_social_accept(request_from(player->hex))
                   : openrac_social_decline(request_from(player->hex)),
                "FRIEND REQUEST"
            );
            refresh_people();
            break;
        case OPENRAC_FRONT_DO_REMOVE_FRIEND:
            check(openrac_social_remove(player->hex), "REMOVE FRIEND");
            refresh_people();
            break;
        case OPENRAC_FRONT_DO_BLOCK:
            block(player, on);
            break;
        case OPENRAC_FRONT_DO_VOLUME: {
            const openrac_social_voice* voice = openrac_social_settings(player->hex);
            openrac_social_set_voice(player->hex, command->value, voice != NULL && voice->muted);
            break;
        }
        case OPENRAC_FRONT_DO_REPORT:
            if (mp_report_player(player->session, command->id, command->text, on)) {
                say(OPENRAC_FRONT_NOTICE_INFO,
                    "REPORT",
                    "Thank you. The server's admins will look at it.");
            } else {
                check(0, "REPORT");
            }
            break;
        case OPENRAC_FRONT_DO_ADMIN:
            moderate(player, command->id, command->value, command->text);
            break;
        default:
            set_mutes(player, command->kind, on);
            break;
    }

    return 1;
}

/* ---- The clan ---- */

/* Makes a clan's tag of its name: the first letters of its words, or of the only one. */
static void clan_tag(char out[6], const char* name) {
    int count = 0;
    const int words = strchr(name, ' ') != NULL;

    for (int n = 0; name[n] != 0 && count < 4; n++) {
        const char c = name[n];
        const int letter =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');

        if (letter && (!words || n == 0 || name[n - 1] == ' ')) {
            out[count++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
        }
    }

    out[count] = 0;
}

/* Whether the account service takes `name`: 1 to 16 letters, digits, spaces, - and _. */
static int clan_name_valid(const char* name) {
    static const char ALLOWED[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 _-";
    const size_t length = strlen(name);

    return length > 0 && length <= 16 && strspn(name, ALLOWED) == length
           && strspn(name, " ") < length;
}

static void clan_command(const openrac_front_command* command) {
    const openrac_social_profile* profile = openrac_social_read();
    const front_player* player = rac3_front_player(command->key);
    const char* hex = player != NULL ? player->hex : "";
    char tag[6];
    int done = 0;

    switch (command->id) {
        case OPENRAC_FRONT_CLAN_CREATE:
            if (!clan_name_valid(command->text)) {
                say(OPENRAC_FRONT_NOTICE_ERROR,
                    "CREATE CLAN",
                    "Use 1 to 16 letters, numbers, spaces, - and _ in the clan's name.");
                return;
            }
            clan_tag(tag, command->text);
            done = openrac_social_clan_create(command->text, tag);
            break;
        case OPENRAC_FRONT_CLAN_LEAVE:
            done = openrac_social_clan_leave();
            break;
        case OPENRAC_FRONT_CLAN_REMOVE:
            done = openrac_social_clan_remove(hex);
            break;
        case OPENRAC_FRONT_CLAN_PROMOTE:
            done = openrac_social_clan_promote(hex);
            break;
        case OPENRAC_FRONT_CLAN_WITHDRAW:
            done = openrac_social_clan_withdraw(hex);
            break;
        case OPENRAC_FRONT_CLAN_MESSAGE:
            done = profile != NULL
                   && openrac_social_clan_message(command->text, profile->clan.message_id);
            break;
        case OPENRAC_FRONT_CLAN_DISBAND:
            done = openrac_social_clan_disband();
            break;
        default:
            break;
    }

    check(done, "CLAN");
}

/* ---- The other commands ---- */

/* Fetches what the screen `id` lists. */
static void open_screen(int id, int again) {
    switch (id) {
        case OPENRAC_FRONT_SERVERS:
            mp_servers_refresh();
            if (again || !mp_city_measuring()) {
                mp_city_open();
            }
            break;
        case OPENRAC_FRONT_ONLINE:
        case OPENRAC_FRONT_FIND:
            ask_games();
            break;
        case OPENRAC_FRONT_FRIENDS:
        case OPENRAC_FRONT_CLAN:
            read_profile(0);
            ask_people(LIST_MIN_MS);
            break;
        default:
            break;
    }
}

static void favourite(uint64_t key, int on) {
    int count;
    const mp_server_row* rows = mp_servers(&count);
    const int n = rac3_front_server(key);
    char address[MP_ADDRESS_BYTES];

    if (n >= 0) {
        mp_net_address(address, rows[n].host, rows[n].port);
        check(
            on ? openrac_social_favourite(address) : openrac_social_unfavourite(address),
            "FAVOURITE"
        );
    }
}

/* Says `text`, or the quick message `quick` where that is not -1, to everyone here or, in a game,
 * to this player's team. */
static void say_line(int team, int quick, const char* text) {
    const int sent =
        openrac_online.send != NULL && openrac_online.send(room.in && team, quick, text);

    if (!sent) {
        mp_func_L39_00688340(SOUND_REFUSED, 0, 0);
        say(OPENRAC_FRONT_NOTICE_INFO,
            "CHAT",
            "The message was not sent. Wait a moment before the next one.");
    }
}

/* Adds the server the player wrote and goes there. */
static void add_and_enter(const char* text) {
    const int added = add_server(text, "ADD A SERVER");

    if (added >= 0) {
        enter_server(added);
    }
}

static void show_rules(uint64_t key) {
    int count;
    const mp_server_row* rows = mp_servers(&count);
    const int n = rac3_front_server(key);

    if (n >= 0) {
        mp_rules_review(rows[n].host, rows[n].port);
    }
}

/* Whether what the player chose needs the server whose rules they declined. */
static int needs_server(const openrac_front_command* command) {
    switch (command->kind) {
        case OPENRAC_FRONT_DO_QUICK_MATCH:
        case OPENRAC_FRONT_DO_CREATE_GAME:
            return 1;
        case OPENRAC_FRONT_DO_OPENED:
        case OPENRAC_FRONT_DO_REFRESH:
            return command->id == OPENRAC_FRONT_FIND || command->id == OPENRAC_FRONT_CREATE
                   || command->id == OPENRAC_FRONT_LOBBY;
        default:
            return 0;
    }
}

/* Asks again for the rules the player declined, now that they want to play there. Returns 1 when
 * the question comes first. */
static int asks_rules(const openrac_front_command* command) {
    if (srv.stream != NULL || !needs_server(command) || !mp_rules_refused()) {
        return 0;
    }

    mp_rules_forget_answer();
    net_login.tried_ms = 0;
    mp_net_srv_ensure();
    wait_for(WAIT_SERVER, SERVER_WAIT_MS, "SERVERS", "Connecting to the server...");
    g_wait.server = net_login.region >= 0 ? mp_net_city_slot(net_login.region) : -1;

    return command->kind != OPENRAC_FRONT_DO_OPENED;
}

/* Looks for a game with a free seat for each player here. */
static void quick_match(void) {
    /* The search joins a game at once. */
    if (!players_ready("QUICK MATCH")) {
        return;
    }
    if (mp_quick_find(-1)) {
        wait_for(WAIT_QUICK, 0, "", "");
    } else {
        say(OPENRAC_FRONT_NOTICE_ERROR, "QUICK MATCH", "You are not connected to a server.");
    }
}

static void carry_out(const openrac_front_command* command) {
    gaddr screen = 0;

    if (rac3_front_local_command(command) || rac3_front_settings_command(command)
        || person_command(command) || asks_rules(command)) {
        return;
    }

    switch (command->kind) {
        case OPENRAC_FRONT_DO_LEAVE_ONLINE:
            g_leaving = 1;
            break;
        case OPENRAC_FRONT_DO_OPENED:
        case OPENRAC_FRONT_DO_REFRESH:
            open_screen(command->id, command->kind == OPENRAC_FRONT_DO_REFRESH);
            rac3_front_records_command(command);
            break;
        case OPENRAC_FRONT_DO_RANKS:
            rac3_front_records_command(command);
            break;
        case OPENRAC_FRONT_DO_QUICK_MATCH:
            quick_match();
            break;
        case OPENRAC_FRONT_DO_CONNECT:
            enter_server(rac3_front_server(command->key));
            break;
        case OPENRAC_FRONT_DO_ADD_SERVER:
            add_and_enter(command->text);
            break;
        case OPENRAC_FRONT_DO_REMOVE_SERVER:
            mp_servers_remove(rac3_front_server(command->key));
            break;
        case OPENRAC_FRONT_DO_SHOW_RULES:
            show_rules(command->key);
            break;
        case OPENRAC_FRONT_DO_FAVOURITE:
            favourite(command->key, command->value);
            break;
        case OPENRAC_FRONT_DO_FILTER:
            rac3_front_filter(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_JOIN_GAME:
            join(rac3_front_world(command->key), command->text);
            break;
        case OPENRAC_FRONT_DO_CREATE_STEP:
            rac3_front_create_step(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_CREATE_TEXT:
            rac3_front_create_text(command->id, command->text);
            break;
        case OPENRAC_FRONT_DO_CREATE_GAME:
            create();
            break;
        case OPENRAC_FRONT_DO_SHOW_MAP:
            rac3_front_show_game(command->key);
            break;
        case OPENRAC_FRONT_DO_ROOM:
            check(mp_room_join(command->id), "CHAT ROOM");
            break;
        case OPENRAC_FRONT_DO_SAY:
            say_line(command->id, -1, command->text);
            break;
        case OPENRAC_FRONT_DO_SAY_QUICK:
            say_line(0, command->id, NULL);
            break;
        case OPENRAC_FRONT_DO_READY:
            if (rac3_mp_ui_screen(&screen) == SCREEN_RESULTS) {
                play_again();
            } else if (rac3_room_ready_here() || players_ready("READY")) {
                rac3_room_toggle_ready();
            }
            break;
        case OPENRAC_FRONT_DO_START:
            if (players_ready("START GAME") && !rac3_mp_ui_start()) {
                say(OPENRAC_FRONT_NOTICE_INFO, "START GAME", "Everyone has to be ready first.");
            }
            break;
        case OPENRAC_FRONT_DO_LEAVE_GAME:
            leave_game();
            break;
        case OPENRAC_FRONT_DO_TEAM:
            rac3_room_team_local(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_SKIN:
            rac3_room_skin_local(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_CLAN:
            clan_command(command);
            break;
        case OPENRAC_FRONT_DO_ANSWER_INVITE:
            answer_invitation((uint32_t)command->id, command->value);
            break;
        default:
            break;
    }
}

/* ---- The commands' way here ---- */

#define COMMANDS 32

static openrac_front_command g_commands[COMMANDS];
static int g_command_count;

/* Takes the player's answer to a message: the game's question, the server's password, a wait. */
static void answer_notice(uint32_t id, int accept, const char* text) {
    question* top = g_question_count > 0 ? &g_questions[g_question_count - 1] : NULL;

    if (top != NULL && top->notice.id == id) {
        if (accept && top->buffer != 0) {
            mp_text_game((char*)G(top->buffer), (size_t)top->size, text);
        }

        top->answer = accept;
        top->done = 1;
    } else if (g_message.id == id) {
        g_message.id = 0;
    } else if (g_wait.notice.id == id) {
        cancel();
    } else if (g_password.id == id) {
        g_password.id = 0;
        /* No password leaves the server's lobby closed. */
        mp_filters_unlock(g_password_session, accept ? text : "");
    } else if (mp_reconnect().reconnecting) {
        mp_reconnect_cancel();
    }
}

/* Takes the player's answer about a server's rules. Without them there is no way in: what waits
 * for it ends, and the list offers the other servers. */
static void answer_rules(uint32_t id, int accept) {
    const int waited = mp_rules_waiting();

    mp_rules_answer(id, accept);

    if (waited && !accept && mp_rules()->id == id) {
        cancel();
        openrac_front_open(OPENRAC_FRONT_SERVERS);
    }
}

void rac3_front_command(const openrac_front_command* command) {
    switch (command->kind) {
        case OPENRAC_FRONT_DO_ANSWER_RULES:
            answer_rules((uint32_t)command->id, command->value);
            return;
        case OPENRAC_FRONT_DO_ANSWER_NOTICE:
            answer_notice((uint32_t)command->id, command->value, command->text);
            return;
        case OPENRAC_FRONT_DO_CANCEL:
            cancel();
            return;
        case OPENRAC_FRONT_DO_TALK:
            openrac_online.voice.push = command->value != 0;
            return;
        case OPENRAC_FRONT_DO_VOICE_ON:
            /* As the question said: nothing is sent unless the button is held, in a game too. */
            openrac_game_set_option("game_voice_push", 1);
            openrac_game_set_option("game_voice", 1);
            return;
        case OPENRAC_FRONT_DO_SERVER:
            rac3_mp_net_ui_action(command->name, command->value, command->text);
            return;
        default:
            break;
    }

    if (g_command_count < COMMANDS) {
        g_commands[g_command_count++] = *command;
    }
}

/* ---- Once an update ---- */

int rac3_front_busy(void) {
    return g_working || g_question_count > 0;
}

void rac3_front_unlock(gaddr mgr) {
    const int32_t session = mp_filters_prompt();

    (void)mgr;

    if (session != 0 && (g_password.id == 0 || g_password_session != session)) {
        g_password = notice_of(
            OPENRAC_FRONT_NOTICE_PASSWORD,
            "SERVER PASSWORD",
            "This server asks for a password.",
            "ENTER",
            "CANCEL"
        );
        g_password_session = session;
    }
}

/* Tells the launcher which server the player plays on, once for each: its list of recent ones. */
static void remember_server(void) {
    static char last[MP_ADDRESS_BYTES];
    char address[MP_ADDRESS_BYTES];
    const int region = net_login.region;

    if (srv.login != LOGIN_READY || region < 0 || region >= lobby.regions_count) {
        return;
    }

    mp_net_address(address, mp_net_city_host(&lobby.regions[region]), lobby.regions[region].port);

    if (strcmp(address, last) != 0) {
        rac3_front_copy(last, sizeof last, address);
        openrac_social_recent(address);
    }
}

/* Keeps what the open screen shows fresh. */
static void refresh_lists(void) {
    const int64_t now = mp_net_host_ms();
    const int screen = openrac_front_screen();

    if ((screen == OPENRAC_FRONT_ONLINE || screen == OPENRAC_FRONT_FIND)
        && now - g_games_asked >= GAMES_EVERY_MS) {
        ask_games();
    }
    if (screen != OPENRAC_FRONT_RESULTS && screen != OPENRAC_FRONT_SETTINGS) {
        ask_people(PEOPLE_EVERY_MS);
    }
    if (now >= g_profile_next) {
        read_profile(!g_profile_renewed);
    }

    remember_server();
}

/* Walks the lobby back to its hub and out of it, where the game asks whether to log out. */
static void tick_leaving(void) {
    gaddr screen = 0;
    const int shown = rac3_mp_ui_screen(&screen);

    if (!g_leaving || shown < 0) {
        return;
    }
    if (shown == SCREEN_HUB) {
        g_leaving = 0;
        rac3_mp_ui_press(GAME_TRIANGLE);
    } else {
        go_to(SCREEN_HUB);
    }
}

/* Does what a bot wants next. Nobody reads its messages, so they go. */
static void tick_bot(void) {
    if (!mp_bot()) {
        return;
    }

    g_message.id = 0;

    switch (mp_bot_wishes()) {
        case MP_BOT_FOLLOW:
            if (g_wait.kind == WAIT_NONE && mp_match_follow_ticket()) {
                wait_for(WAIT_PARTY, FOLLOW_WAIT_MS, "JOIN GAME", "Joining the game...");
            }

            break;
        case MP_BOT_READY:
            rac3_room_toggle_ready();
            break;
        case MP_BOT_AGAIN:
            play_again();
            break;
        default:
            break;
    }
}

void rac3_front_update(gaddr mgr) {
    /* The game waits for an answer: press its button once there is one. */
    question* asked = answered_question(mgr);

    if (asked != NULL) {
        GREF(int32_t, mgr + MGR_REQUESTS) = MGR_BACK;
        return;
    }
    if (rac3_front_busy()) {
        return;
    }
    if (!g_shown) {
        g_command_count = 0;
        return;
    }
    /* A screen is about to change: what comes next belongs to the new one. */
    if (GREF(int32_t, mgr + MGR_REQUESTS) != MGR_NO_REQUEST
        || GREF(int32_t, mgr + MGR_POPUP) >= 0) {
        return;
    }

    g_working = 1;
    forget_second_player();

    if (g_command_count > 0) {
        const openrac_front_command command = g_commands[0];

        memmove(g_commands, g_commands + 1, sizeof g_commands - sizeof g_commands[0]);
        g_command_count--;
        carry_out(&command);
    } else if (!rac3_front_local()) {
        tick_bot();
        tick_wait();
        tick_opened();
        tick_leaving();
        refresh_lists();
    }

    g_working = 0;
}

void rac3_front_opened(int shown) {
    if (g_shown == shown) {
        return;
    }

    g_shown = shown;

    if (!shown) {
        forget_second_player();
        openrac_online.voice.push = 0;
        g_command_count = g_leaving = 0;
        g_message.id = g_password.id = 0;
        g_games_asked = g_people_asked = g_profile_next = 0;
        g_profile_renewed = 1;
        if (g_wait.kind != WAIT_CALL) {
            stop_waiting();
        }
    }
}

void rac3_front_fill_messages(openrac_front_state* state) {
    const mp_reconnect_state link = mp_reconnect();
    static openrac_front_notice lost;

    fill_invitation(state);

    /* The game's question first: nothing else goes on until it is answered. */
    if (g_question_count > 0) {
        state->notice = g_questions[g_question_count - 1].notice;
    } else if (link.reconnecting) {
        if (lost.id == 0) {
            lost = notice_of(OPENRAC_FRONT_NOTICE_BUSY, "CONNECTION LOST", "", "", "GIVE UP");
        }
        openrac_say_count(
            lost.text,
            sizeof lost.text,
            link.seconds_left,
            "Your seat is kept. Trying to connect again, {0} second left...",
            "Your seat is kept. Trying to connect again, {0} seconds left...",
            NULL
        );
        state->notice = lost;
        return;
    } else if (g_password.id != 0 && g_password_session == mp_filters_prompt()) {
        state->notice = g_password;
    } else if (g_message.id != 0) {
        state->notice = g_message;
    } else if (g_wait.kind != WAIT_NONE && g_wait.kind != WAIT_QUICK && !mp_rules_waiting()) {
        state->notice = g_wait.notice;
    }

    lost.id = 0;
}
