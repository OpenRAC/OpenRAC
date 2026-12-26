/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The Medius lobby, answered here instead of by the retail servers. The game's library sends its
 * requests (MediusSendLobbyMessage, class and type, then the struct) to mp_net_lobby_request; the
 * replies are queued here and given back through the library's own dispatcher during MediusUpdate
 * (mp_standins.c), so the library and the menus run as on the console.
 *
 * Owns `lobby`, the table of replies the lobby knows (`lobby_replies`), and the game's CREATE page
 * (the players spinner). The city list is mp_cities.c, the stats requests are mp_stats.c. */

#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_parts.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_rules.h"
#include "mp_social.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

static const lobby_reply lobby_replies[] = {
    {1, 0x03, 1, 0x04, 0x030, 0}, /* LOBBY_SESSION_OPEN_REQUEST */
    {1, 0x05, 1, 0x06, 0x01C, 0}, /* LOBBY_SESSION_CLOSE_REQUEST */
    {1, 0x07, 1, 0x08, 0x0C4, 0}, /* LOBBY_LOGIN_REQUEST */
    {1, 0x11, 1, 0x12, 0x01C, 0}, /* LOBBY_CAREER_STATS_UPLOAD_REQUEST */
    {1, 0x15, 1, 0x16, 0x01C, 0}, /* LOBBY_LOGOUT_REQUEST */
    {1, 0x17, 1, 0x18, 0x020, 0}, /* LOBBY_ACCOUNT_ID_REQUEST */
    {1, 0x1B, 1, 0x1C, 0x030, 0}, /* LOBBY_KEEP_ALIVE_REQUEST */
    {1, 0x25, 1, 0x26, 0x0B8, 0}, /* LOBBY_CHANNEL_JOIN_REQUEST */
    {1, 0x2F, 1, 0x30, 0x148, 1}, /* LOBBY_GAME_PLAYER_LIST_REQUEST */
    {1, 0x31, 1, 0x32, 0x148, 0}, /* LOBBY_ACCOUNT_INFO_REQUEST */
    {1, 0x33, 1, 0x34, 0x18C, 0}, /* LOBBY_GAME_INFO_REQUEST */
    {1, 0x35, 1, 0x36, 0x064, 0}, /* LOBBY_CHANNEL_INFO_REQUEST */
    {1, 0x39, 1, 0x3A, 0x070, 0}, /* LOBBY_PLAYER_FIND_REQUEST */
    {1, 0x3F, 1, 0x40, 0x01C, 0}, /* LOBBY_BUDDY_ADD_REQUEST */
    {1, 0x41, 1, 0x42, 0x01C, 0}, /* LOBBY_BUDDY_REMOVE_REQUEST */
    {1, 0x47, 1, 0x48, 0x120, 1}, /* LOBBY_LICENCE_TEXT_REQUEST (EndOfText) */
    {1, 0x4B, 1, 0x4D, 0x40C, 1}, /* LOBBY_NEWS_REQUEST */
    {1, 0x4C, 1, 0x4D, 0x40C, 1}, /* LOBBY_ALL_NEWS_REQUEST */
    {1, 0x4E, 1, 0x4F, 0x01C, 0}, /* LOBBY_GAME_LIST_FILTER_ADD_REQUEST */
    {1, 0x50, 1, 0x51, 0x01C, 0}, /* LOBBY_GAME_LIST_FILTER_REMOVE_REQUEST */
    {1, 0x54, 1, 0x55, 0x020, 0}, /* LOBBY_CLAN_CREATE_REQUEST */
    {1, 0x56, 1, 0x57, 0x01C, 0}, /* LOBBY_CLAN_DISBAND_REQUEST */
    {1, 0x58, 1, 0x59, 0x168, 0}, /* LOBBY_CLAN_BY_ID_REQUEST */
    {1, 0x5A, 1, 0x5B, 0x148, 0}, /* LOBBY_CLAN_BY_NAME_REQUEST */
    {1, 0x5C, 1, 0x5D, 0x01C, 0}, /* LOBBY_CLAN_LEADER_TRANSFER_REQUEST */
    {1, 0x60, 1, 0x61, 0x01C, 0}, /* LOBBY_CLAN_MEMBER_REMOVE_REQUEST */
    {1, 0x62, 1, 0x63, 0x01C, 0}, /* LOBBY_CLAN_INVITE_REQUEST */
    {1, 0x64, 1, 0x65, 0x118, 1}, /* LOBBY_CLAN_INVITATION_LIST_REQUEST */
    {1, 0x66, 1, 0x67, 0x01C, 0}, /* LOBBY_CLAN_INVITATION_REPLY_REQUEST */
    {1, 0x68, 1, 0x69, 0x01C, 0}, /* LOBBY_CLAN_INVITATION_REVOKE_REQUEST */
    {1, 0x6A, 1, 0x6B, 0x01C, 0}, /* LOBBY_CLAN_CHALLENGE_REQUEST */
    {1, 0x6C, 1, 0x6D, 0x0EC, 1}, /* LOBBY_CLAN_MESSAGE_LIST_REQUEST */
    {1, 0x6E, 1, 0x6F, 0x01C, 0}, /* LOBBY_CLAN_MESSAGE_POST_REQUEST */
    {1, 0x70, 1, 0x71, 0x01C, 0}, /* LOBBY_CLAN_MESSAGE_EDIT_REQUEST */
    {1, 0x72, 1, 0x73, 0x01C, 0}, /* LOBBY_CLAN_MESSAGE_DELETE_REQUEST */
    {1, 0x74, 1, 0x75, 0x01C, 0}, /* LOBBY_CLAN_CHALLENGE_REPLY_REQUEST */
    {1, 0x76, 1, 0x77, 0x01C, 0}, /* LOBBY_CLAN_CHALLENGE_REVOKE_REQUEST */
    {1, 0x78, 1, 0x79, 0x028, 1}, /* LOBBY_CLAN_CHALLENGE_HISTORY_REQUEST */
    {1, 0x7A, 1, 0x7B, 0x114, 1}, /* LOBBY_CLAN_INVITATIONS_SENT_REQUEST */
    {1, 0x7C, 1, 0x7D, 0x170, 1}, /* LOBBY_MY_CLAN_REQUEST */
    {1, 0x7E, 1, 0x7F, 0x0F0, 1}, /* LOBBY_CLAN_ALL_MESSAGES_REQUEST */
    {1, 0x82, 1, 0x83, 0x1C4, 1}, /* LOBBY_CLAN_CHALLENGE_LIST_REQUEST */
    {1, 0x84, 1, 0x85, 0x01C, 0}, /* LOBBY_CLAN_STATS_UPLOAD_REQUEST */
    {1, 0x88, 1, 0x89, 0x028, 0}, /* LOBBY_WORLD_SECURITY_REQUEST */
    {1, 0x8C, 1, 0x8D, 0x064, 1}, /* LOBBY_CITY_LIST_REQUEST */
    {1, 0x96, 1, 0x97, 0x01C, 0}, /* LOBBY_CHAT_TOGGLE_REQUEST */
    {1, 0x98, 1, 0x99, 0x05C, 0}, /* LOBBY_CHAT_TEXT_CHECK_REQUEST */
    {1, 0xA3, 1, 0xA4, 0x01C, 0}, /* LOBBY_LOCALE_SET_REQUEST */
    {1, 0xA5, 1, 0xA6, 0x0C8, 0}, /* LOBBY_FILE_CREATE_REQUEST */
    {1, 0xA7, 1, 0xA9, 0x028, 0}, /* LOBBY_FILE_UPLOAD_REQUEST */
    {1, 0xAA, 1, 0xAB, 0x0C8, 0}, /* LOBBY_FILE_CLOSE_REQUEST */
    {1, 0xAC, 1, 0xAD, 0x1FC, 0}, /* LOBBY_FILE_DOWNLOAD_REQUEST */
    {1, 0xC0, 1, 0xC1, 0x048, 1}, /* LOBBY_IGNORE_LIST_REQUEST */
    {1, 0xC2, 1, 0xC3, 0x01C, 0}, /* LOBBY_IGNORE_ADD_REQUEST */
    {1, 0xC4, 1, 0xC5, 0x01C, 0}, /* LOBBY_IGNORE_REMOVE_REQUEST */
    {1, 0xD2, 1, 0xD3, 0x048, 1}, /* LOBBY_CLAN_LADDER_REQUEST */
    {1, 0xD6, 1, 0xD7, 0x0D0, 1}, /* LOBBY_BUDDY_LIST_REQUEST */
    {1, 0xDA, 1, 0xDB, 0x1DC, 1}, /* LOBBY_CLAN_MEMBER_LIST_REQUEST */
    {1, 0xDC, 1, 0xDD, 0x0D0, 1}, /* LOBBY_CHANNEL_PLAYER_LIST_REQUEST */
    {1, 0xEA, 1, 0xEB, 0x190, 1}, /* LOBBY_GAME_LIST_REQUEST */
    {1, 0xF1, 1, 0xF2, 0x024, 0}, /* LOBBY_LADDER_POSITION_REQUEST */
    {1, 0xF3, 1, 0x24, 0x0BC, 0}, /* LOBBY_GAME_JOIN_REQUEST */
    {1, 0xF4, 1, 0x1E, 0x020, 0}, /* LOBBY_GAME_CREATE_REQUEST */
    {4, 0x0B, 1, 0xCF, 0x01C, 0}, /* LOBBY_LADDER_STATS_WRITE_REQUEST */
    {4, 0x0D, 4, 0x0E, 0x1B0, 0}, /* LOBBY_LADDER_STATS_READ_REQUEST */
    {4, 0x0F, 1, 0xF0, 0x1D8, 1}, /* LOBBY_LADDER_PAGE_REQUEST */
    {4, 0x12, 4, 0x13, 0x034, 0}, /* LOBBY_CHANNEL_FILTER_SET_REQUEST */
    {4, 0x14, 1, 0x22, 0x020, 0}, /* LOBBY_CHANNEL_CREATE_REQUEST */
    {4, 0x15, 1, 0xED, 0x080, 1}, /* LOBBY_CHANNEL_LIST_REQUEST */
};

struct net_lobby_queue_state lobby_queue[LOBBY_QUEUE];

int lobby_queued;
static int lobby_first;

#define ADVERT_VERSION 1

struct net_lobby_state lobby;

/* Logged in at a hub: the game server comes from its list. */
int mp_net_hub_logged_in(void) {
    return !net_login.direct && hub.stream != NULL && hub.login == LOGIN_READY;
}

/* A zero stats id still needs a nonzero Medius identity for staging. Use the id the
 * hub gave this guest, outside the range used to represent remote party members. */
int32_t mp_net_login_id(void) {
    if (net_login.hubless) {
        return net_login.hubless_session;
    }
    if (net_login.direct) {
        return srv.session;
    }
    return net_login.account > 0 ? net_login.account : hub.session;
}

/* A city gets its own challenge on its own link, after its feature offer. */
void mp_net_srv_ensure(void) {
    if (mp_resume_active() || mp_rules_waiting()) {
        return;
    }
    /* A game server named directly (no hub), whose link went (srv_lost): greeted again under the
     * login's name, so the lobby is not left without a server until the player logs in again. */
    if (net_login.direct) {
        const int64_t now = mp_net_host_ms();

        /* Not linked, a name to greet with, and the last try SERVER_RETRY_MS ago or more. */
        if (srv.stream == NULL && net_login.name[0] != 0
            && !mp_rules_declined(net_login.host, atoi(net_login.port))
            && (net_login.tried_ms == 0 || now - net_login.tried_ms >= SERVER_RETRY_MS)) {
            net_login.tried_ms = now;
            mp_net_srv_open(net_login.name);
        }

        return;
    }

    /* A removed selection must not silently become the first city. */
    if ((!net_login.hubless && !mp_net_hub_logged_in()) || srv.stream != NULL
        || lobby.regions_count == 0 || net_login.picked == -2) {
        return;
    }

    const int k = net_login.picked >= 0 && net_login.picked < lobby.regions_count
                      ? net_login.picked
                      : mp_net_first_city();
    const char* host = mp_net_city_host(&lobby.regions[k]);

    /* The player said no to its rules: they are asked again only when the player goes there. */
    if (mp_rules_declined(host, lobby.regions[k].port)) {
        return;
    }

    const int64_t now = mp_net_host_ms();

    /* A failed server is tried again only after SERVER_RETRY_MS, not on every lobby request. */
    if (net_login.tried_ms != 0 && now - net_login.tried_ms < SERVER_RETRY_MS) {
        return;
    }

    net_login.tried_ms = now;
    char port[16];

    snprintf(port, sizeof port, "%d", (int)lobby.regions[k].port);
    char city[NET_CITY_LONG_TEXT + 1];

    mp_net_city_text(k, NET_CITY_LONG_TEXT, city, sizeof city);
    rac3_mp_log("[info] rac3: online: city %s\n", city);

    /* A failed connection is left for the retry above. */
    if (!mp_net_link_open(&srv, host, port, net_login.name)) {
        return;
    }

    net_login.region = k;
}

/* The lobby channel's name, as the game reads it: "CY", its city's LocationID less 40 in eight hex
 * digits, a space, then the channel's number at +0xB. The channel is the one city's the game asked
 * for (its channel filter, lobby_filter_city): the city lobby (L39_006BD408) looks that LocationID
 * up in its city list (the server's cities, or its own five, 75 Veldin to 79 Orxon) and goes back to
 * ONLINE PLAY when it is not there; a created game (L39_0069AEF0) takes its city from it. Before any
 * filter, the city picked at login. The channel picker (L39_006DB948) reads the number. */
static void lobby_channel_name(char* out, size_t size) {
    const int k = net_login.picked >= 0 && net_login.picked < lobby.regions_count
                      ? net_login.picked
                      : mp_net_first_city();
    int slot = k < lobby.regions_count ? mp_net_city_slot(k) : 0;

    /* The city of the channels asked for is the channel's own. */
    if (lobby.channel_city >= 40) {
        slot = lobby.channel_city - 40;
    }

    snprintf(
        out, size, "CY%08X %02X", (unsigned)(slot < 0 ? 0 : slot), 0u
    ); /* the lobby shows channel 0 as "[1]" */
}

/* The city a LOBBY_CHANNEL_FILTER_SET_REQUEST for city channels names: the LocationID of its
 * lowest city bit (+0x1C bit k is LocationID 40 + k, +0x20 bit k 72 + k), 0 for another filter
 * (a game's chat channel, or a cleared one). The city select (L39_006B22B0) sets it before it
 * picks the channel to join. */
static int lobby_filter_city(const uint8_t* req, size_t size) {
    /* Only a set filter (+0x28 1) of city channels (+0x18 1) names a city. */
    if (size < 0x2C || get32(req + 0x18) != 1 || get32(req + 0x28) != 1) {
        return 0;
    }

    /* The two masks are read in turn, the first's 32 cities before the second's. */
    for (int m = 0; m < 2; m++) {
        const uint32_t bits = (uint32_t)get32(req + 0x1C + 4 * m);

        /* A mask of all ones clears the filter: it names no city. */
        if (bits == UINT32_MAX) {
            return 0;
        }

        /* The lowest bit set is the city. */
        for (int k = 0; k < 32; k++) {
            /* Each bit is one LocationID. */
            if (bits & (1u << k)) {
                return 40 + 32 * m + k;
            }
        }
    }

    return 0;
}

/* The session ended at the hub (the game logs out): the game server's link goes with it, unless
 * this console is in a game there. */
static void hub_logout(void) {
    mp_servers_close();
    mp_rules_close();
    mp_rules_forget_answer();

    /* Closing the authenticated link releases its stats grant. Signed logins have no token. */
    if (hub.stream != NULL) {
        mp_net_link_close(&hub);
    }
    lobby.login_waiting = 0;
    lobby.watching = 0;
    lobby.regions_count = 0;
    lobby.city = 0;
    lobby.channel_city = 0;
    lobby.city_count = 0;
    memset(lobby.city_ids, 0, sizeof lobby.city_ids);
    mp_net_stats_forget();

    /* The game server's link goes with the session, unless the player is still in a game on it. */
    if (!room.in) {
        net_login.account = 0;
        net_login.picked = -1;
        net_login.hubless = net_login.hubless_session = net_login.direct = 0;
        net_login.name[0] = 0;
        mp_net_srv_close();
        mp_chat_logout();
        mp_net_lobby_forget_server();
        net_login.tried_ms = 0;
    }

    rac3_mp_log("[info] rac3: online: logged out\n");
}

/* Queues a Medius reply of class `cls` and type `type` for the next MediusUpdate; a full queue
 * drops it with a warning. */
void mp_net_lobby_push(int cls, int type, const uint8_t* body, size_t size) {
    /* Keep slots for awaited replies, including the blocking text check. */
    const int limit = cls == 1 && type == 0x3c   ? 16
                      : cls == 1 && type == 0x99 ? LOBBY_QUEUE
                                                 : LOBBY_QUEUE - 1;
    if (lobby_queued >= limit || size + 2 > LOBBY_REPLY_MAX) {
        rac3_mp_log("[warning] rac3: online: lobby reply %d/0x%02x dropped\n", cls, type);
        return;
    }

    if (!lobby_queued) {
        lobby_first = 0;
    }
    const int at = (lobby_first + lobby_queued) % LOBBY_QUEUE;
    lobby_queue[at].len = (uint16_t)(size + 2);
    lobby_queue[at].bytes[0] = (uint8_t)cls;
    lobby_queue[at].bytes[1] = (uint8_t)type;
    memcpy(lobby_queue[at].bytes + 2, body, size);
    lobby_queued++;

    /* The log line is written only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: online: lobby reply %d/0x%02x, %zu bytes, status %d\n",
            cls,
            type,
            size,
            size >= M_STATUS + 4 ? get32(body + M_STATUS) : 0
        );
    }
}

/* MediusUpdate dispatches through func_00152FB8. A callback can queue more
 * replies or pump recursively. Pop before dispatch so every entry survives
 * until its own callback, even when the ring was full on entry. */
void mp_net_lobby_dispatch(gaddr buf) {
    const int count = lobby_queued;
    for (int i = 0; i < count && lobby_queued; i++) {
        const int length = lobby_queue[lobby_first].len;
        memcpy(G(buf), lobby_queue[lobby_first].bytes, length);
        lobby_first = (lobby_first + 1) % LOBBY_QUEUE;
        lobby_queued--;
        GFN(int (*)(int, int, int, int, int, int),
            RAC3_MADDR(0x00152FB8u))(0, 0, 0, (int)buf, length, 0);
    }
}

/* Returns the row of lobby_replies for a request of class `cls` and type `type`, or NULL for one
 * the lobby does not answer. */
const lobby_reply* mp_net_lobby_reply_of(int cls, int type) {
    /* The table is short, so it is searched in order. */
    for (size_t i = 0; i < sizeof lobby_replies / sizeof lobby_replies[0]; i++) {
        /* A request is known by its class and type together. */
        if (lobby_replies[i].cls == cls && lobby_replies[i].type == type) {
            return &lobby_replies[i];
        }
    }

    return NULL;
}

/* A reply to REQ: its MessageID (the first 21 bytes) echoed, the status, the rest zero; a list's
 * EndOfList set. */
void mp_net_lobby_start(uint8_t* reply, const lobby_reply* r, const uint8_t* req, int32_t status) {
    memset(reply, 0, r->size);
    memcpy(reply, req, 21);
    reply[20] = 0;
    put32(reply + M_STATUS, status);

    /* A list reply is the only entry, so its EndOfList is set. */
    if (r->list) {
        put32(reply + r->size - 4, 1);
    }
}

/* A NetConnectionInfo (0x9C bytes) naming world WORLD: nothing connects to it, but the game copies
 * it into the next connect. */
static void lobby_connect_info(uint8_t* p, int32_t world) {
    put32(p + 0x00, 1);
    put32(p + 0x04, 1);
    put_text(p + 0x08, "127.0.0.1", 16);
    put32(p + 0x18, M_PORT);
    put32(p + 0x34, world);
    put_text(p + 0x78, "OPENRACSESSION01", 17);
}

/* The UID creator and channels 14/15 have four-bit identities. The release and
 * the wide-room audit can impose a lower cap on both server and guest admission. */
int mp_net_width(void) {
    _Static_assert(RAC3_ROOM_LIMIT == 8 || RAC3_ROOM_LIMIT == 16, "online player limit");
    const int disc = rac3_mp_wide_limit();
    return disc < RAC3_ROOM_LIMIT ? disc : RAC3_ROOM_LIMIT;
}

/* HELLO carries the client's own width. Only the current server's UI can
 * lower the limit for a new game, never a previous city's description. */
int mp_net_max_players(void) {
    const int cap = mp_net_width();
    const int offered = rac3_mp_ui_max_players(cap);
    return offered >= 2 && offered < cap ? offered : cap;
}

/* The server and the optional test limit may lower the spinner ceiling.
 * The selected game size, including a smaller private game, is the request. */
static int32_t net_host_max_players(int32_t game) {
    const int limit = mp_net_max_players();
    return game < 2 ? 2 : game > limit ? limit : game;
}

/* The CREATE page (level 39's screen 0x0069A630, built by 0x00699838): its number of players
 * (widget 3, a spinner the constructor makes with value 8, from 2 to 8) offers up to the room's
 * most (ROOM_MAX, or OPENRAC_RAC3_MAX_PLAYERS) online, where the tables can grow (mp_wide.c). The
 * game's own value stays 8 until the player turns it up; LOCAL PLAY keeps its 8. */
#define CREATE_WIDGETS 0x110u    /* the screen's widget pointers */
#define CREATE_PLAYERS_WIDGET 3u /* the number of players */
#define SPINNER_MAX 0x70u        /* a spinner's largest value (its constructor 0x00682840) */

#define SPINNER_VALUE 0x64u /* a spinner's value, then its smallest at +0x6C */
#define SPINNER_STEP 0x74u  /* its step; the players spinner counts from 2 by 1 */

/* Metropolis, the first of two maps the port has no split-screen program of on PAL's disc (levels
 * 54 and 55). The other is Blackwater City. */
#define PAL_WHOLE_SCREEN_MAP 4

static gaddr create_locals;
static gaddr create_players; /* the page's players spinner, from its constructor */
static int create_seats;     /* the players here of a game the front end makes, 0 none */

void mp_net_create_seats(int seats) {
    create_seats = seats;
}

/* The generated constructor takes and returns the same guest address. Earlier
 * PAL headers spell that word int, while pointer prototypes use gaddr. */
typedef __typeof__(mp_func_L39_00699838__game(0)) create_screen_addr;

/* Builds the CREATE page as the game does, then keeps its players spinner for mp_net_create_page_sync.
 *
 * Replaces the game's func_L39_00699838 (rac3-decomp, src/levels/39_multiplayer_menu/ui/mp_create_init.c). */
create_screen_addr mp_func_L39_00699838(create_screen_addr screen) {
    const create_screen_addr r = mp_func_L39_00699838__game(screen);

    create_locals = GREF(gaddr, (gaddr)screen + 0x128u);
    create_players = GREF(gaddr, (gaddr)screen + CREATE_WIDGETS + 4u * CREATE_PLAYERS_WIDGET);
    return r;
}

static int admitted_players = 1; /* the players here the last request to enter a game named */

/* func_L39_006D34D8 writes net+12 only after JOIN succeeds. At request time
 * func_L39_006A3AB0 has set the split flag, in the game's own screens alone: the front end keeps
 * the player's choice itself. CREATE still has widget 6's count. */
int mp_net_local_players(void) {
    /* Outside a room, whichever menus are up know. */
    if (!room.in && rac3_front_shown()) {
        return rac3_front_seats();
    }
    /* The game's own menus keep the split flag. */
    if (!room.in) {
        return GREF(uint8_t, NET_BLOCK + 0xAA) ? 2 : 1;
    }
    return GREF(int32_t, NET_BLOCK + 12) == 2 ? 2 : 1;
}

int mp_net_ask_players(void) {
    admitted_players = mp_net_local_players();

    return admitted_players;
}

int mp_net_admitted_players(void) {
    return admitted_players;
}

int mp_net_map_seats(int map) {
    /* The other discs have a split-screen program of every map that needs one. */
#ifdef RAC3_PAL
    return map == PAL_WHOLE_SCREEN_MAP || map == PAL_WHOLE_SCREEN_MAP + 1 ? 1 : 2;
#else
    (void)map;

    return 2;
#endif
}

int mp_net_advert_map(const game_advert* ad) {
    return (int)((uint32_t)ad->field3 >> 3 & 31) - 1;
}

/* The optional trailing bytes count players, not connections. func_L39_006D34D8
 * has not set net+12 yet. CREATE still owns the locals spinner at this point.
 * The retail Find Game screen uses LIST then JOIN. The server's direct FIND
 * shares the same tail and omits the description or code. */
void mp_net_admission(int op, const char* label) {
    int locals = mp_net_local_players();
    if (op == PARTY_CREATE && create_seats) {
        locals = create_seats;
    } else if (op == PARTY_CREATE && !mp_match_creating() && create_locals) {
        locals = GREF(int32_t, create_locals + SPINNER_VALUE) == 2 ? 2 : 1;
    }

    admitted_players = locals;

    if (srv.locked && srv.unlocking < 0) {
        srv.unlocking = 0;
    }
    if (srv.locked || srv.unlocking == 1 || mp_filters_admit(op, label, locals)) {
        return;
    }
    mp_net_srv_begin(PACKET_PARTY, op);
    if (op != PARTY_FIND) {
        mp_net_srv_text(label);
    }
    mp_net_srv_text(NET_FAMILY);
    mp_net_srv_u8(locals);
    if (op == PARTY_CREATE) {
        mp_net_srv_u8(lobby.own.max_players);
    }
    mp_net_srv_end();
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: admission session=%d op=%d locals=%d capacity=%d\n",
            srv.session,
            op,
            locals,
            op == PARTY_CREATE ? lobby.own.max_players : lobby.join_capacity
        );
    }
}

/* A game list can be requested immediately after a change of city. */
void mp_net_request_list(void) {
    if (srv.locked && srv.unlocking < 0) {
        srv.unlocking = 0;
    }
    if (srv.locked || srv.unlocking == 1) {
        return;
    }
    if (srv.filters) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LIST2);
        mp_net_srv_u8(MP_POLICY_VERSION);
        mp_net_srv_text(NET_FAMILY);
        mp_net_srv_u8(mp_net_local_players());
        mp_net_srv_end();
        return;
    }
    mp_net_srv_begin(PACKET_PARTY, PARTY_LIST);
    mp_net_srv_text(NET_FAMILY);
    mp_net_srv_u8(LIST_ADVERTS);
    mp_net_srv_end();
}

/* func_L39_006DA878 consumes a channel result under the original MessageID.
 * Never signal a successful connection before the region has accepted the secret. */
void mp_net_lobby_reply_channel(int status) {
    if (!lobby.channel_waiting) {
        return;
    }
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0x25);
    uint8_t reply[0xB8];
    mp_net_lobby_start(reply, r, lobby.channel_req, status);
    if (status == M_SUCCESS) {
        lobby_connect_info(reply + M_BODY, M_WORLD_LOBBY);
    }
    mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    memset(lobby.channel_req, 0, sizeof lobby.channel_req);
    lobby.channel_waiting = 0;
}

void mp_net_lobby_channel(void) {
    char secret[33];
    mp_password_read(secret, lobby.channel_req + 0x2C);
    if (!srv.locked && !secret[0]) {
        mp_net_lobby_reply_channel(M_SUCCESS);
    } else if (!mp_filters_secure()) {
        mp_net_lobby_reply_channel(M_INVALID_PASSWORD);
    } else if (secret[0]) {
        mp_filters_unlock(srv.session, secret);
        memset(lobby.channel_req + 0x2C, 0, MP_PASSWORD_BYTES);
    }
}

/* Medius can issue these while the city is still authenticating. They retain their
 * original MessageIDs and timeouts. Send only requests still waiting at acceptance. */
void mp_net_lobby_ready(void) {
    if (lobby.channel_waiting) {
        mp_net_lobby_channel();
    }
    if (srv.locked || srv.unlocking == 1) {
        return;
    }
    if (lobby.list_waiting) {
        mp_net_request_list();
    }
    if (lobby.create_waiting) {
        mp_net_admission(PARTY_CREATE, lobby.own.name);
    }
    if (lobby.join_waiting) {
        mp_net_admission(PARTY_JOIN, lobby.join_code);
    }
}

/* The page is built when the multiplayer menu opens, before the player logs in, and kept: the
 * spinner's largest value follows the console's state each time the lobby runs, the room's most
 * while connected, the game's own 8 otherwise. */
void mp_net_create_page_sync(void) {
    /* The spinner is touched only while it is still the players spinner of a built page. */
    if (create_players == 0 || GREF(int32_t, create_players + SPINNER_STEP) != 1
        || GREF(int32_t, create_players + 0x6Cu) != 2) {
        return; /* not built yet, or the page's memory is the level's no longer */
    }

    const int most = lobby.connected ? mp_net_max_players() : 8;

    /* The spinner's memory is written only when its largest value changes. */
    if (GREF(int32_t, create_players + SPINNER_MAX) != most) {
        GREF(int32_t, create_players + SPINNER_MAX) = most;

        /* A value past the new largest is brought down to it. */
        if (GREF(int32_t, create_players + SPINNER_VALUE) > most) {
            GREF(int32_t, create_players + SPINNER_VALUE) = most;
        }
    }
}

/* The settings of a game as LOBBY_GAME_INFO_REQUEST and the game list give them, from a
 * LOBBY_GAME_CREATE_REQUEST. */
static void advert_from_create(game_advert* a, const uint8_t* req) {
    memset(a, 0, sizeof *a);
    a->min_players = get32(req + 0x2C);
    a->max_players = net_host_max_players(get32(req + 0x30));
    a->level = get32(req + 0x34);
    memcpy(a->name, req + 0x38, 63);
    a->skill = get32(req + 0xB8);
    a->rules = get32(req + 0xBC);
    a->field1 = get32(req + 0xC0);
    a->field2 = get32(req + 0xC4);
    a->field3 = get32(req + 0xC8);
    a->host_type = get32(req + 0xCC);
}

/* ...and from the host's LOBBY_GAME_REPORT, which the host's own LOBBY_GAME_INFO_REQUEST poll must
 * see again. */
static void advert_from_report(game_advert* a, const uint8_t* rep) {
    memcpy(a->name, rep + 0x1C, 63);
    a->name[63] = 0;
    memcpy(a->stats, rep + 0x5C, 256);
    a->min_players = get32(rep + 0x15C);
    a->max_players = room.in ? room.capacity : net_host_max_players(get32(rep + 0x160));
    a->level = get32(rep + 0x164);
    a->skill = get32(rep + 0x168);
    a->rules = get32(rep + 0x16C);
    a->field1 = get32(rep + 0x170);
    a->field2 = get32(rep + 0x174);
    a->field3 = get32(rep + 0x178);
    a->status = get32(rep + 0x17C);
}

/* func_L39_006D4688 and func_L39_006D4A68 both append without a bounds
 * check. Enumerate actual settings slots (including both locals) up to the
 * smaller table, even when the negotiated game width is larger. */
static lobby_roster active_roster(void) {
    lobby_roster result = {0};
    const int settings = GREF(gaddr, RAC3_MADDR(0x00241640u)) != 0;
    /* In a wider room keep this console's rows selectable even when it
     * joined after the eighth player. Keep retail order at normal widths. */
    const int passes = room.capacity > MEDIUS_PLAYERS ? 2 : 1;
    int32_t named[MEDIUS_PLAYERS] = {0};
    for (int pass = 0; settings && pass < passes; pass++) {
        for (int i = 0; i < room.capacity && result.count < MEDIUS_PLAYERS; i++) {
            const int client = GREF(int16_t, rac3_mp_wide_settings(0xE0, i));
            const member* m = mp_net_room_member_at(client);
            if (!m || m->excluded || m->away || (passes == 2 && (m->id != srv.session) != pass)) {
                continue;
            }
            const int k = result.count++;
            result.account[k] = GREF(int32_t, rac3_mp_wide_settings(0x150, i));
            memcpy(result.name[k], G(rac3_mp_wide_settings(0, i)), RAC3_ROOM_NAME - 1);

            /* The name every other screen shows is the server's ("Guest host"); a second seat on
             * the same console has only its own. */
            int second = 0;
            for (int n = 0; n < k; n++) {
                second |= named[n] == m->id;
            }
            named[k] = m->id;
            if (!second && m->name[0]) {
                snprintf(result.name[k], RAC3_ROOM_NAME, "%.15s", m->name);
            }
        }
    }
    /* Medius can ask for its own roster before the DME session is joined. */
    if (!result.count && !dme.joined) {
        for (int pass = 0; pass < passes; pass++) {
            for (int i = 0; i < room.count && result.count < MEDIUS_PLAYERS; i++) {
                const member* m = &room.m[i];
                if (m->excluded || m->away || (passes == 2 && (m->id != srv.session) != pass)) {
                    continue;
                }
                const int k = result.count++;
                result.account[k] = mp_net_member_game_id(m);
                snprintf(result.name[k], RAC3_ROOM_NAME, "%.15s", m->name);
            }
        }
    }
    return result;
}

/* The server treats the advert as opaque. Its 512 bytes leave 151 after the
 * version-1 prefix. Each optional row holds a full AccountID and 14 name bytes. */
#define ADVERT_BASE 361
#define ADVERT_NAME 14

/* The advert on the wire: a version byte, ten little-endian words, the name and the stats. */
static void srv_advert(const game_advert* a) {
    const int32_t words[10] =
        {a->min_players,
         a->max_players,
         a->level,
         a->skill,
         a->rules,
         a->field1,
         a->field2,
         a->field3,
         a->status,
         a->host_type};
    mp_net_srv_u8(ADVERT_VERSION);
    mp_net_srv_bytes(words, sizeof words);
    mp_net_srv_bytes(a->name, sizeof a->name);
    mp_net_srv_bytes(a->stats, sizeof a->stats);
    mp_net_srv_u8(a->roster.count);
    for (int i = 0; i < a->roster.count; i++) {
        mp_net_srv_i32(a->roster.account[i]);
        mp_net_srv_bytes(a->roster.name[i], ADVERT_NAME);
    }
}

/* L39_006CC360 packs the weapon flags and skill tier into separate bytes.
 * L39_006BD290 shows four tiers, with eight added for the second set. */
static int advert_fields(const game_advert* ad) {
    const uint32_t skill = (uint32_t)ad->skill;
    const uint32_t tier = skill >> 24;
    const uint32_t options = (uint32_t)ad->field3;
    /* The channel is zero before selection, world 2 in the lobby or a quick match level. */
    if (ad->level != 0 && ad->level != M_WORLD_LOBBY && (ad->level < 40 || ad->level > 55)) {
        return 0;
    }
    if ((skill & 0x00FFFF00u) || (tier > 4 && (tier < 9 || tier > 12)) || (options & 0x00038700u)
        || (ad->host_type != 0 && ad->host_type != 4) || ad->roster.count > ad->max_players) {
        return 0;
    }
    /* The game's world report clears all 256 stats bytes (MP_PROTOCOL.md 4.3). */
    static const uint8_t empty[256] = {0};
    return !memcmp(ad->stats, empty, sizeof empty)
           && mp_advert_valid(
               ad->min_players,
               ad->max_players,
               ad->level,
               ad->rules,
               options,
               ad->status,
               ad->max_players
           );
}

/* Skip the entire advert on failure. Lists and invitations share the same checks. */
int mp_net_advert_read(game_advert* a, reader* r, size_t n) {
    memset(a, 0, sizeof *a);

    /* A short advert is skipped whole and leaves `a` zeroed. */
    if (n < ADVERT_BASE || r->n < n) {
        r->p += n < r->n ? n : r->n;
        r->n -= n < r->n ? n : r->n;
        return 0;
    }

    const uint8_t* p = r->p;
    const int version = p[0];
    int valid = n <= 512 && memchr(p + 41, 0, 64) != NULL;
    int32_t w[10];

    memcpy(w, p + 1, sizeof w);
    a->min_players = w[0];
    a->max_players = w[1];
    a->level = w[2];
    a->skill = w[3];
    a->rules = w[4];
    a->field1 = w[5];
    a->field2 = w[6];
    a->field3 = w[7];
    a->status = w[8];
    a->host_type = w[9];
    memcpy(a->name, p + 41, 64);
    a->name[63] = 0;
    memcpy(a->stats, p + 105, 256);
    if (n > ADVERT_BASE) {
        reader rows = {p + ADVERT_BASE, n - ADVERT_BASE};
        const int count = mp_net_rd_u8(&rows);
        if (count > MEDIUS_PLAYERS || rows.n != (size_t)count * (4 + ADVERT_NAME)) {
            valid = 0;
        } else {
            a->roster.count = count;
            for (int i = 0; i < count; i++) {
                a->roster.account[i] = mp_net_rd_i32(&rows);
                memcpy(a->roster.name[i], rows.p, ADVERT_NAME);
                rows.p += ADVERT_NAME;
                rows.n -= ADVERT_NAME;
            }
        }
    }
    r->p += n;
    r->n -= n;

    if (!valid || version != ADVERT_VERSION || !advert_fields(a)) {
        memset(a, 0, sizeof *a);
        return 0;
    }
    return 1;
}

/* Sends this console's game settings to the server as its party's advert. */
void mp_net_lobby_send_advert(void) {
    /* Only a party member with a live link and room in the buffer sends its advert. */
    if (!room.in || room.host != srv.session || srv.stream == NULL || !mp_net_srv_room(512)) {
        return;
    }

    lobby.own.roster = active_roster();
    room.next_advert = mp_net_host_ms() + LIST_MIN_MS;
    room.advert_due = 0;
    lobby.own.max_players = room.capacity;
    if (room.started) {
        lobby.own.status = 2;
    }
    mp_net_srv_begin(PACKET_PARTY, PARTY_ADVERT);
    srv_advert(&lobby.own);
    mp_net_srv_end();
}

/* The host may receive its game report before the corresponding settings
 * slots arrive. Check the names again within the shared PARTY request budget. */
void mp_net_lobby_refresh_advert(void) {
    if (room.host == srv.session && !room.started && mp_net_host_ms() >= room.next_advert) {
        const lobby_roster current = active_roster();
        if (room.advert_due || memcmp(&lobby.own.roster, &current, sizeof current)) {
            mp_net_lobby_send_advert();
        } else {
            room.next_advert = mp_net_host_ms() + 500;
        }
    }
}

/* A new server starts with the vanilla description. Finish old Medius requests
 * under their original MessageIDs before allowing a list from another city. */
void mp_net_lobby_forget_server(void) {
    /* Pending secrets and MessageIDs belong only to this link. */
    mp_net_lobby_reply_channel(M_SERVER_ERROR);
    if (lobby.create_waiting) {
        mp_net_lobby_reply_create_failed();
    }
    if (lobby.join_waiting) {
        mp_net_lobby_reply_join(M_GAME_NOT_FOUND, get32(lobby.join_req + 0x28));
    }
    lobby.games_count = 0;
    lobby.listed_ms = 0;
    lobby.own_valid = 0;
    net_login.tried_ms = 0;
    net_login.region = -1;
    if (lobby.list_waiting) {
        mp_net_lobby_reply_list();
    }
    if (lobby.news_waiting) {
        mp_net_lobby_reply_news();
    }
}

/* func_L39_0068BAD8 saves the selected LocationID at net+0x70. Find's
 * func_L39_006CC930 instead sends option 13 in field 7. Any/Quick Play use
 * the profile city, falling back to the first server only for an unset city. */
static int select_city(int city) {
    if ((!net_login.hubless && !mp_net_hub_logged_in()) || room.in || lobby.join_waiting
        || lobby.create_waiting) {
        return 1;
    }
    if (!city) {
        city = GREF(int32_t, NET_BLOCK + 0x70);
        /* Honor City Select. An unset or absent profile city falls back to the first login. */
        if (net_login.hubless && net_login.picked >= 0
            && (city < 40 || city >= 40 + NET_CITIES || !lobby.city_ids[city - 40])) {
            city = 40 + mp_net_city_slot(net_login.picked);
        }
    }

    int k = city >= 40 && city < 100 ? city - 40 : mp_net_first_city();

    if (k >= NET_CITIES) {
        k = -2;
    } else if (lobby.city_count && city >= 40 && lobby.city_ids[k] >= 0) {
        const int32_t server = lobby.city_ids[k];
        for (k = 0; k < lobby.regions_count && lobby.regions[k].id != server; k++) {
        }
    }
    if (k >= lobby.regions_count) {
        k = lobby.regions_count ? -2 : -1;
    }
    if (net_login.picked != k || (srv.stream != NULL && net_login.region != k)) {
        mp_net_srv_close();
        mp_net_lobby_forget_server();
        mp_rules_close();
        net_login.picked = k;
        net_login.tried_ms = 0;
    }
    if (k < 0) {
        return 0;
    }
    mp_net_srv_ensure();
    return 1;
}

int mp_net_city_enter(int k) {
    const int slot = k >= 0 && k < lobby.regions_count ? mp_net_city_slot(k) : -1;

    if (slot < 0 || room.in) {
        return 0;
    }

    /* The player asks for it: at once, and whatever the answer was last time. */
    mp_rules_forget_answer();
    net_login.tried_ms = 0;

    /* From the one server that took the login to another of the player's. */
    if (net_login.direct) {
        net_login.direct = 0;
        net_login.hubless = 1;
        net_login.hubless_session = srv.session;
    }

    lobby.city = lobby.channel_city = 40 + slot;
    GREF(int32_t, NET_BLOCK + 0x70) = lobby.city;

    return select_city(lobby.city);
}

/* Returns the listed game with world id `world`, or NULL when the list does not have it. */
static const listed_game* lobby_game(int32_t world) {
    /* The game list is short, so it is searched in order. */
    for (int i = 0; i < lobby.games_count; i++) {
        /* The world id is the game's name for a listed game. */
        if (lobby.games[i].world == world) {
            return &lobby.games[i];
        }
    }

    return mp_match_game(world);
}

/* Answers the game's waiting login request with `status`, the account id and the lobby world. */
void mp_net_lobby_reply_login(int32_t status) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0x07);
    uint8_t reply[0xC4];

    mp_net_lobby_start(reply, r, lobby.login, status);
    put32(reply + M_BODY, mp_net_login_id());
    put32(reply + 0x24, M_WORLD_LOBBY);
    lobby_connect_info(reply + 0x28, M_WORLD_LOBBY);
    mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    lobby.login_waiting = 0;
}

/* LOBBY_CITY_LIST_ENTRY (0x64 bytes: +0x18 the location id, +0x1C its name, +0x5C the status, +0x60
 * EndOfList), one record per region; the city select lists them. */
void mp_net_lobby_reply_locations(void) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0x8C);
    uint8_t reply[0x64];

    mp_net_city_snapshot();
    mp_city_open();
    /* Each region the hub lists is one city record, the last one marked EndOfList. */
    for (int i = 0; i < lobby.regions_count; i++) {
        const int slot = mp_net_city_slot(i);
        if (mp_net_log()) {
            rac3_mp_log("[info] rac3: city listed slot=%d id=%d\n", slot, lobby.regions[i].id);
        }
        mp_net_lobby_start(reply, r, lobby.locations_req, 0);
        put32(reply + 0x18, 40 + slot); /* the city select keeps ids 40..99 only */
        char city[NET_CITY_TEXT + 1];

        mp_net_city_text(i, NET_CITY_TEXT, city, sizeof city);
        put_text(reply + M_BODY, city, 64);
        put32(reply + 0x5C, M_SUCCESS);
        put32(reply + 0x60, i == lobby.regions_count - 1);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }

    /* An empty list still answers the request, with one record saying no result. */
    if (lobby.regions_count == 0) {
        mp_net_lobby_start(reply, r, lobby.locations_req, 0);
        put32(reply + 0x5C, M_NO_RESULT);
        put32(reply + 0x60, 1);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);

        /* An empty city list says nothing on its own: the player is told why, once until a game
         * server is listed again. */
        if (!lobby.no_cities_told && !net_login.direct) {
            lobby.no_cities_told = 1;
            rac3_mp_ui_notice("No OpenRAC game server is online right now. Try again later.");
        }
    } else {
        lobby.no_cities_told = 0;
    }

    lobby.locations_waiting = 0;
}

/* Answers the game's waiting game list request with one record per listed game, up to its page
 * size. */
void mp_net_lobby_reply_list(void) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0xEA);
    uint8_t reply[0x190];
    int shown = 0;
    /* The request's PageSize (+0x18): the list drops records past it (L39_006D55E0). */
    const int page = lobby.list_req[0x18] | lobby.list_req[0x19] << 8;
    const int count = page > 0 && page < lobby.games_count ? page : lobby.games_count;

    /* Each listed game becomes one record, the last one marked EndOfList. */
    for (int i = 0; i < count; i++) {
        const listed_game* g = &lobby.games[i];

        mp_net_lobby_start(reply, r, lobby.list_req, M_SUCCESS);
        put32(reply + M_BODY, g->world);
        put16(reply + 0x20, (int16_t)g->players);
        put16(reply + 0x22, (int16_t)g->ad.min_players);
        put16(reply + 0x24, (int16_t)g->ad.max_players);
        put32(reply + 0x28, g->ad.level);
        put32(reply + 0x2C, g->ad.skill);
        put32(reply + 0x30, g->ad.rules);
        put32(reply + 0x34, g->ad.field1);
        put32(reply + 0x38, g->ad.field2);
        put32(reply + 0x3C, g->ad.field3);
        put32(reply + 0x40, !!(g->policy.flags & MP_LOCKED));
        /* The game's own screens refuse a started match, so an open one says it waits. */
        const int waits = g->policy.flags & MP_OPEN_MATCH;

        put32(reply + 0x44, waits ? 1 : g->policy.phase ? 2 : g->ad.status);
        put32(reply + 0x48, g->ad.host_type);
        memcpy(reply + 0x4C, g->ad.name, 64);
        memcpy(reply + 0x8C, g->ad.stats, 256);
        put32(reply + 0x18C, i == count - 1);

        /* Each record is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: online: game list %d/%d: world %d %.16s, %d players, rules %d\n",
                i + 1,
                count,
                g->world,
                g->ad.name,
                g->players,
                g->ad.rules
            );
        }

        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
        shown++;
    }

    /* An empty list still answers the request, with one record saying no result. */
    if (shown == 0) {
        mp_net_lobby_start(reply, r, lobby.list_req, M_NO_RESULT);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }

    lobby.list_waiting = 0;
}

/* Answers the game's info request `req` for world `world` with that game's settings, or game not
 * found. */
static void lobby_reply_game_info(const uint8_t* req, int32_t world) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0x33);
    uint8_t reply[0x18C];
    const game_advert* a = NULL;
    int players = 1;
    int32_t max_players = 0;

    /* The host's own game is answered from its own settings, not from the server's list. */
    if (room.in && world == room.world) {
        a = &lobby.own;
        players = rac3_room_count();
        if (players < 1) {
            players = mp_net_local_players();
        }
        /* func_L39_006D3A30 compares its own first acknowledgement byte-for-byte
         * to the create form. The listing and actual admission always use room.capacity. */
        max_players = lobby.create_echo ? get32(lobby.create_req + 0x30) : a->max_players;
        lobby.create_echo = 0;
    } else {
        const listed_game* g = lobby_game(world);

        /* A game no longer listed is answered as not found. */
        if (g != NULL) {
            a = &g->ad;
            players = g->players;
        }
    }

    mp_net_lobby_start(reply, r, req, a != NULL ? M_SUCCESS : M_GAME_NOT_FOUND);

    /* Only a game that was found has settings to fill in. */
    if (a != NULL) {
        put32(reply + M_BODY, GFN(int (*)(void), RAC3_MADDR(0x00183BDCu))());
        put32(reply + 0x20, a->min_players);
        put32(reply + 0x24, max_players != 0 ? max_players : a->max_players);
        put32(reply + 0x28, a->level);
        put32(reply + 0x2C, a->skill);
        put32(reply + 0x30, players);
        memcpy(reply + 0x34, a->stats, 256);
        memcpy(reply + 0x134, a->name, 64);
        put32(reply + 0x174, a->rules);
        put32(reply + 0x178, a->field1);
        put32(reply + 0x17C, a->field2);
        put32(reply + 0x180, a->field3);
        put32(reply + 0x184, a->status);
        put32(reply + 0x188, a->host_type);
    }

    mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
}

/* Answers the game's waiting join request with `status` and the connection info of world
 * `world`. */
void mp_net_lobby_reply_join(int32_t status, int32_t world) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0xF3);
    uint8_t reply[0xBC];

    if (!mp_match_finish(status == M_SUCCESS)) {
        mp_net_lobby_start(reply, r, lobby.join_req, status);
        put32(reply + M_BODY, get32(lobby.join_req + 0x50));
        lobby_connect_info(reply + 0x20, world);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
    lobby.join_waiting = 0;
    memset(lobby.join_req + 0x30, 0, MP_PASSWORD_BYTES);
    if (status != M_SUCCESS) {
        mp_net_party_cancel();
    }
}

/* LOBBY_GAME_CREATE_REQUEST refused: the game's own "cannot create" (a DME error). */
void mp_net_lobby_reply_create_failed(void) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0xF4);
    uint8_t reply[0x20];

    if (!mp_match_finish(0)) {
        mp_net_lobby_start(reply, r, lobby.create_req, -987);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
    lobby.create_waiting = 0;
    memset(lobby.create_req + 0x78, 0, MP_PASSWORD_BYTES);
    lobby.own_valid = 0;
    mp_net_party_cancel();
}

/* LOBBY_NEWS_ENTRY (0x40C bytes: +0x1C the announcement's id, +0x20 its text, 1000 bytes, +0x408
 * EndOfList), from the server's description: its message of the day, then its announcements; none
 * (NoResult) without a description or text. func_L39_006DD9B0 keeps the entries in arrival order;
 * a text starting with "{RATCHET3_LOBBY_SETTINGS}" is the game's lobby settings, which it reads and
 * does not keep. The ANNOUNCEMENTS screen (func_L39_0068DDC8) prints entry i >> 1 for each i below
 * the count, so with two or more entries every one shows twice and the second half never; a tips
 * entry ("{TIP}") is skipped there and read by the tips ticker instead. Retail's own servers sent
 * one entry; the texts the screen prints go out joined in one, with the space the screen puts
 * between entries (D_L39_00247C30), and the settings and tips entries in their own. */
void mp_net_lobby_reply_news(void) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, lobby.news_type);
    uint8_t reply[0x40C];

    char texts[1 + 8][1000];
    int count = 0;

    /* The lobby's texts, at most nine, the empty ones left out. */
    for (int n = 0; count < 9 && rac3_mp_ui_news(n, texts[count], sizeof texts[0]); n++) {
        count += texts[count][0] != 0;
    }

    /* The entries: settings first, the shown texts in one, then the tips. */
    const char* entries[1 + 8 + 1];
    char shown[1000];
    size_t used = 0;
    int total = 0;
    for (int i = 0; i < count; i++) {
        if (!strncmp(texts[i], "{RATCHET3_LOBBY_SETTINGS}", 25)) {
            entries[total++] = texts[i];
        }
    }
    for (int i = 0; i < count; i++) {
        if (strncmp(texts[i], "{RATCHET3_LOBBY_SETTINGS}", 25) && strncmp(texts[i], "{TIP}", 5)) {
            /* What does not fit the entry's 999 letters is left out, never a two-byte letter's
             * half. */
            size_t at = 0;
            const size_t length = strlen(texts[i]);
            if (used && used + 1 < sizeof shown - 1) {
                shown[used++] = ' ';
            }
            while (at < length && used < sizeof shown - 1) {
                const size_t step = (unsigned char)texts[i][at] >= 128 && at + 1 < length ? 2 : 1;
                if (used + step > sizeof shown - 1) {
                    break;
                }
                memcpy(shown + used, texts[i] + at, step);
                used += step;
                at += step;
            }
        }
    }
    shown[used] = 0;
    if (used) {
        entries[total++] = shown;
    }
    for (int i = 0; i < count; i++) {
        if (!strncmp(texts[i], "{TIP}", 5)) {
            entries[total++] = texts[i];
        }
    }

    /* One entry each, the last marked as the list's end. */
    for (int i = 0; i < total; i++) {
        mp_net_lobby_start(reply, r, lobby.news_req, M_SUCCESS);
        put32(reply + M_BODY, i + 1);
        put_text(reply + 0x20, entries[i], 1000);
        put32(reply + 0x408, i == total - 1);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }

    /* No text at all: the game's NoResult. */
    if (total == 0) {
        mp_net_lobby_start(reply, r, lobby.news_req, M_NO_RESULT);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }

    lobby.news_waiting = 0;
}

/* Answers the lobby's requests that waited too long for the server, or, with `server_gone`, every
 * one that waited for the game server, whose link went: the list last known, a game not found, a
 * create that failed, and (a game server named directly being the login's link) a failed login. */
void mp_net_lobby_give_up(int server_gone) {
    const int64_t now = mp_net_host_ms();

    /* The server waits for the player, who reads its rules: every wait begins after that. */
    if (mp_rules_waiting()) {
        lobby.login_ms = lobby.list_ms = lobby.create_ms = lobby.join_ms = now;
        lobby.channel_ms = lobby.locations_ms = lobby.news_ms = now;
        return;
    }

    /* The network timeout starts at submission. Entering the password can
     * take longer than the normal join timeout on the on-screen keyboard. */
    if (!server_gone && srv.unlocking == 2) {
        lobby.list_ms = lobby.join_ms = lobby.create_ms = now;
        return;
    }
    if ((lobby.channel_waiting || srv.unlocking == 1)
        && (server_gone || now - lobby.channel_ms >= PARTY_GIVE_UP_MS)) {
        srv.unlocking = -1;
        mp_net_lobby_reply_channel(M_SERVER_ERROR);
    }

    /* A game list request waiting past LIST_GIVE_UP_MS: the list last known. */
    if (lobby.list_waiting && (server_gone || now - lobby.list_ms >= LIST_GIVE_UP_MS)) {
        mp_net_lobby_reply_list();
    }

    /* A join waiting past PARTY_GIVE_UP_MS: a game not found. */
    if (lobby.join_waiting && (server_gone || now - lobby.join_ms >= PARTY_GIVE_UP_MS)) {
        mp_net_lobby_reply_join(M_GAME_NOT_FOUND, get32(lobby.join_req + 0x28));
    }

    /* A create waiting past PARTY_GIVE_UP_MS: a create that failed. */
    if (lobby.create_waiting && (server_gone || now - lobby.create_ms >= PARTY_GIVE_UP_MS)) {
        mp_net_lobby_reply_create_failed();
    }

    /* A news request waiting past NEWS_WAIT_MS: the texts known so far. */
    if (lobby.news_waiting && (server_gone || now - lobby.news_ms >= NEWS_WAIT_MS)) {
        mp_net_lobby_reply_news();
    }

    /* A login waiting past LOGIN_GIVE_UP_MS, or a direct login whose server went: a failed login.
     * */
    if (lobby.login_waiting
        && ((server_gone && (net_login.direct || net_login.hubless))
            || now - lobby.login_ms >= LOGIN_GIVE_UP_MS)) {
        mp_net_lobby_reply_login(M_LOGIN_FAILED);
    }
    /* The cities: the hub's watch that listed none (an empty list is the game's own "none"), or a
     * game server's PACKET_REGIONS that never came back. */
    const int64_t cities_wait = lobby.watching ? CITIES_WATCH_MS : CITIES_GIVE_UP_MS;

    /* A city list waiting past its wait, or a direct login's whose server went: the cities known.
     * */
    if (lobby.locations_waiting
        && ((server_gone && (net_login.direct || net_login.hubless))
            || (lobby.watching && mp_net_hub_cities() && now - lobby.watched_ms >= CITIES_QUIET_MS)
            || now - lobby.locations_ms >= cities_wait)) {
        mp_net_lobby_reply_locations();
    }
}

/* func_L39_006D48C8 supplies a world at +0x28. A pre-join query must never
 * expose this console's unrelated current party, even if the list just changed. */
static void lobby_reply_players(const uint8_t* req, int32_t world) {
    const lobby_reply* r = mp_net_lobby_reply_of(1, 0x2F);
    uint8_t reply[0x148];
    const int active = room.in && world == room.world;
    const listed_game* game = lobby_game(world);
    const lobby_roster rows = active ? active_roster() : game ? game->ad.roster : (lobby_roster){0};
    const int count = rows.count > MEDIUS_PLAYERS ? MEDIUS_PLAYERS : rows.count;
    const member* self = mp_net_room_member(srv.session);
    for (int i = 0; i < count; i++) {
        mp_net_lobby_start(reply, r, req, M_SUCCESS);
        put32(reply + M_BODY, rows.account[i]);
        put_text(reply + 0x20, rows.name[i], 32);
        if (active && self && rows.account[i] == mp_net_member_game_id(self)
            && stats.career_known) {
            memcpy(reply + 0x40, stats.career, CAREER_BYTES);
        }
        put32(reply + 0x144, i == count - 1);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
    if (!count) {
        mp_net_lobby_start(reply, r, req, active || game ? M_NO_RESULT : M_GAME_NOT_FOUND);
        mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
    }
}

/* One request of the game's Medius library: answered here, or once the server answers. */
void mp_net_lobby_request(int cls, int type, const uint8_t* req, size_t size) {
    const lobby_reply* r = mp_net_lobby_reply_of(cls, type);
    uint8_t reply[LOBBY_REPLY_MAX];

    /* The request is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: online: lobby request %d/0x%02x, %zu bytes\n", cls, type, size);
    }

    /* The host's game report changes its party's advert, so it is handled before the replies. */
    if (cls == 1 && type == 0x00 && size >= 0x180) {
        /* LOBBY_GAME_REPORT: the host's game as it is now, listed with its party. */
        game_advert before = lobby.own;

        advert_from_report(&lobby.own, req);
        lobby.own_valid = 1;

        /* The advert goes to the server only when the game's settings changed. */
        if (room.in && room.host == srv.session && memcmp(&before, &lobby.own, sizeof before)) {
            room.advert_due = 1;
            mp_net_lobby_refresh_advert();
        }

        return;
    }

    /* Leaving the game world while in a party leaves the party on the server too. */
    if (cls == 1 && type == 0x49 && size >= 0x18 && get32(req + 0x14) == 2 && room.in
        && srv.stream != NULL) {
        /* LOBBY_PRESENCE_UPDATE (left the game world): the game is left, so is its party. */
        mp_net_party_leave();
        return;
    }

    if ((cls << 8 | type) == LOBBY_CHAT_LINE) {
        mp_chat_request(req, size);
        return;
    }
    if (size < 21) {
        return;
    }
    /* A request the table does not list gets no reply. */
    if (r == NULL) {
        return; /* no reply: reports, user state, the DNAS post */
    }

    /* Level 39 uses the same list callbacks for the hub and player details. */
    if (mp_social_request(r, req, size)) {
        const int action = r->cls << 8 | r->type;
        if (action == LOBBY_IGNORE_ADD_REQUEST || action == LOBBY_IGNORE_REMOVE_REQUEST) {
            mp_room_refresh();
        }
        return;
    }

    /* Ladder and career requests go to the hub when logged in there. */
    if (mp_net_stats_request_from_game(cls, type, req, size)) {
        return;
    }

    mp_net_lobby_start(reply, r, req, M_SUCCESS);

    /* Each request the lobby knows fills its own reply fields. */
    switch (cls << 8 | type) {
        case LOBBY_SESSION_OPEN_REQUEST: /* the session key */
            put_text(reply + M_BODY, "OPENRACSESSION01", 17);
            break;
        case LOBBY_LOGIN_REQUEST: {
            /* Medius supplies a name and password. Keep only the MessageID and guest name.
             * The launcher's signing device is the same across local disc profiles. */
            memcpy(lobby.login, req, sizeof lobby.login);

            if ((net_login.direct || net_login.hubless) ? srv.login == LOGIN_READY
                                                        : mp_net_hub_logged_in()) {
                mp_net_lobby_reply_login(M_SUCCESS);
                return;
            }

            if (size < 0x26 + 16) {
                mp_net_lobby_reply_login(M_LOGIN_FAILED);
                return;
            }
            char typed[17] = {0};
            memcpy(typed, req + 0x26, 16);
            mp_text_name(typed, sizeof typed, typed, NULL);

            /* The server takes plain letters. A name with none of them is as good as empty. */
            mp_text_plain(
                net_login.requested,
                sizeof net_login.requested,
                typed,
                sizeof typed,
                rac3_front_letters()
            );
            mp_text_name(
                net_login.requested, sizeof net_login.requested, net_login.requested, NULL
            );
            mp_rules_forget_answer();
            snprintf(lobby.name, sizeof lobby.name, "%s", net_login.requested);
            snprintf(net_login.name, sizeof net_login.name, "%s", lobby.name);
            if (net_login.direct ? mp_net_srv_open(lobby.name) : mp_net_hub_open(lobby.name)) {
                lobby.login_waiting = 1;
                lobby.login_ms = mp_net_host_ms();
            } else {
                mp_net_lobby_reply_login(M_LOGIN_FAILED);
            }
            return;
        }
        case LOBBY_SESSION_CLOSE_REQUEST: /* the game logs out */
        case LOBBY_LOGOUT_REQUEST:
            hub_logout();
            break;
        case LOBBY_KEEP_ALIVE_REQUEST:
            put_text(reply + M_BODY, "127.0.0.1", 20);
            break;
        case LOBBY_WORLD_SECURITY_REQUEST: {
            /* func_L39_006DE380 returns +0x24 to both the city and Join Game. */
            const int32_t world = size >= 0x30 ? get32(req + 0x28) : -1;
            const listed_game* game = lobby_game(world);
            put32(reply + M_BODY, world);
            put32(
                reply + 0x24,
                game ? !!(game->policy.flags & MP_LOCKED) : world == M_WORLD_LOBBY && srv.locked
            );
            break;
        }
        case LOBBY_CHANNEL_JOIN_REQUEST:
            if (size < sizeof lobby.channel_req) {
                put32(reply + M_STATUS, M_SERVER_ERROR);
                break;
            }
            mp_net_srv_ensure();
            memcpy(lobby.channel_req, req, sizeof lobby.channel_req);
            lobby.channel_ms = mp_net_host_ms();
            lobby.channel_waiting = 1;
            if (srv.unlocking < 0) {
                srv.unlocking = 0;
            }
            if (!srv.stream) {
                mp_net_lobby_reply_channel(M_SERVER_ERROR);
            } else if (srv.login == LOGIN_READY && !srv.unlocking) {
                mp_net_lobby_channel();
            }
            return;
        case LOBBY_GAME_PLAYER_LIST_REQUEST: /* the party's members */
            lobby_reply_players(req, size >= 0x2C ? get32(req + 0x28) : 0);
            return;
        case LOBBY_GAME_INFO_REQUEST:
            lobby_reply_game_info(req, size >= 0x2C ? get32(req + 0x28) : 0);
            return;
        case LOBBY_CHAT_TEXT_CHECK_REQUEST: {
            /* func_L39_006DD608 spins until this reply. No network round trip. */
            char text[129];
            if (size != 0x6c || !mp_chat_check(req + 0x2c, text)) {
                put32(reply + M_STATUS, -0x3c7);
            } else {
                mp_text_game((char*)reply + M_BODY, 64, text);
            }
            break;
        }
        case LOBBY_LICENCE_TEXT_REQUEST: /* no text: the page is passed by (mp_ui.c) */
            select_city(0);
            break;
        case LOBBY_NEWS_REQUEST: /* the server's message of the day and announcements */
        case LOBBY_ALL_NEWS_REQUEST:
            select_city(0);
            memcpy(lobby.news_req, req, sizeof lobby.news_req);
            lobby.news_type = type;

            /* The game server's description (its lobby text) may still be on the way: the answer
             * waits for it a little (mp_net_lobby_give_up), as the lobby's own requests wait. */
            if (srv.stream != NULL && !srv.ui_answered
                && (srv.state != 1 || (srv.features & FEATURE_UI))) {
                lobby.news_waiting = 1;
                lobby.news_ms = mp_net_host_ms();
                return;
            }

            mp_net_lobby_reply_news();
            return;
        case LOBBY_CITY_LIST_REQUEST: { /* the hub's regions, the game's city list */
            memcpy(lobby.locations_req, req, sizeof lobby.locations_req);

            if (net_login.hubless) {
                mp_net_lobby_reply_locations();
                return;
            }
            /* The hub's list; a game server named directly that lists regions (one from before
             * the hub) its own. A server that takes no PACKET_REGIONS closes on it: the game's
             * own cities then. */
            net_link* from = !net_login.direct ? &hub : &srv;

            /* The hub's list is kept current (SERVERS_WATCH): answered at once, unless the watch
             * has barely begun and its servers are still on the way. */
            if (from == &hub && lobby.watching) {
                const int wait = mp_net_hub_cities() ? CITIES_QUIET_MS : CITIES_WATCH_MS;

                if (mp_net_host_ms() - lobby.watched_ms < wait) {
                    lobby.locations_waiting = 1;
                    lobby.locations_ms = mp_net_host_ms();
                    return;
                }

                mp_net_lobby_reply_locations();
                return;
            }

            /* A link that is down or takes no PACKET_REGIONS gets no list, and the game shows its
             * own cities. */
            if (from->stream == NULL || !(from->features & FEATURE_REGIONS)) {
#ifndef RAC3_PAL
                /* NTSC-U's level 39 has no cities of its own (PAL's five, 75 Veldin to 79 Orxon):
                 * on an empty list it offers its fallback "LIMBO", whose channel the city lobby
                 * (L39_006BD408) then finds in no list and leaves for ONLINE PLAY. The game server
                 * named directly is the one city, LocationID 40, the channel lobby_channel_name
                 * gives for slot 0. */
                if (from == &srv && from->stream != NULL) {
                    put32(reply + 0x18, 40);
                    put_text(reply + M_BODY, "OpenRAC", 64);
                    put32(reply + 0x5C, M_SUCCESS);
                    put32(reply + 0x60, 1);
                    break;
                }
#endif
                put32(reply + 0x5C, M_NO_RESULT);
                break;
            }

            lobby.locations_waiting = 1;
            lobby.locations_ms = mp_net_host_ms();

            /* The request goes on the link the list comes from. */
            if (from == &hub) {
                mp_net_hub_begin(PACKET_REGIONS, -1);
            } else {
                mp_net_srv_begin(PACKET_REGIONS, -1);
            }

            mp_net_srv_text(NET_FAMILY);
            mp_net_srv_end();
            return;
        }
        case LOBBY_CHANNEL_FILTER_SET_REQUEST: { /* it carries the city chosen: its game server */
            const int city = lobby_filter_city(req, size);

            /* The channels listed next are that city's. */
            if (city) {
                lobby.channel_city = city;
            }

            if (size >= 0x2C && get32(req + 0x28) == 1
                && (net_login.hubless || mp_net_hub_logged_in())) {
                const uint32_t bits = (uint32_t)get32(req + M_BODY);
                for (int k = 0; bits != UINT32_MAX && k < NET_CITIES; k++) {
                    if (bits & (1u << k)) {
                        lobby.city = 40 + k;
                        select_city(lobby.city);
                        break;
                    }
                }
            }

            /* The filter's bytes are logged only when OPENRAC_RAC3_NET_LOG asks for it. */
            if (mp_net_log()) {
                char hex[3 * 0x30 + 1];

                /* At most the first 0x30 bytes are logged, as hex. */
                for (size_t k = 0; k < size && k < 0x30; k++) {
                    snprintf(hex + 3 * k, 4, "%02x ", req[k]);
                }

                rac3_mp_log("[info] rac3: online: lobby world filter %s\n", hex);
            }

            break;
        }
        case LOBBY_CHANNEL_LIST_REQUEST: { /* one numbered channel ("%02X" at name + 0xB) */
            char name[32];
            lobby_channel_name(name, sizeof name);
            put32(reply + M_BODY, M_WORLD_LOBBY);
            put16(reply + 0x20, (int16_t)mp_chat_population());
            put16(reply + 0x22, 32);
            put32(reply + 0x24, srv.locked);
            put32(reply + 0x28, 1);
            put_text(reply + 0x3C, name, 64);
            break;
        }
        case LOBBY_CHANNEL_INFO_REQUEST: { /* the city lobby and a created game read the name */
            char name[32];
            lobby_channel_name(name, sizeof name);
            put_text(reply + M_BODY, name, 64);
            put32(reply + 0x5C, mp_chat_population());
            put32(reply + 0x60, 32);
            break;
        }
        case LOBBY_CHANNEL_PLAYER_LIST_REQUEST: {
            char channel[32], name[32];
            int32_t id;
            lobby_channel_name(channel, sizeof channel);
            const int total = mp_chat_population();
            for (int i = 0; i < total; i++) {
                mp_chat_channel_player(i, name, &id);
                mp_net_lobby_start(reply, r, req, M_SUCCESS);
                put32(reply + M_BODY, id);
                put_text(reply + 0x20, name, 32);
                put32(reply + 0x40, 2);
                put32(reply + 0x44, M_WORLD_LOBBY);
                put32(reply + 0x48, -1);
                put_text(reply + 0x4C, channel, 64);
                put32(reply + r->size - 4, i == total - 1);
                mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
            }
            return;
        }
        case LOBBY_PLAYER_FIND_REQUEST: {
            /* func_L39_006D9BC0 keeps the buddy row when there is no location.
             * Presence never discloses a game or city, except the game this console is
             * already in: a member of it is found there, ApplicationType 0 (+0x40) and its
             * world (+0x44). Player Details then asks for that world's settings, which the
             * port knows, instead of world zero (GAME NOT FOUND). */
            int found = 0;
            if (size >= 0x30 && get32(req + 0x28) == 0 && room.in) {
                const int32_t account = get32(req + 0x2C);
                for (int i = 0; i < room.count; i++) {
                    if (mp_net_member_game_id(&room.m[i]) == account) {
                        put32(reply + 0x44, room.world);
                        put32(reply + 0x48, account);
                        put_text(reply + 0x4C, room.m[i].name, 32);
                        put32(reply + 0x6C, 1);
                        found = 1;
                        break;
                    }
                }
            }
            if (!found) {
                put32(reply + M_STATUS, M_NO_RESULT);
            }
            break;
        }
        case LOBBY_CHANNEL_CREATE_REQUEST:
            put32(reply + M_BODY, M_WORLD_LOBBY);
            break;
        case LOBBY_GAME_LIST_FILTER_ADD_REQUEST:
            if (size >= 0x34 && get32(req + 0x28) == 7 && get32(req + 0x2C) == 2) {
                const int city = get32(req + 0x30);
                lobby.city = city >= 40 && city < 100 ? city : 0;
                select_city(lobby.city);
            }
            break;
        case LOBBY_GAME_LIST_FILTER_REMOVE_REQUEST:
            if (size >= 0x2C && get32(req + 0x28) == 7) {
                lobby.city = 0;
            }
            break;
        case LOBBY_GAME_LIST_REQUEST: /* the server's parties of this game */
            if (!select_city(lobby.city)) {
                put32(reply + M_STATUS, M_NO_RESULT);
                break;
            }
            memcpy(lobby.list_req, req, sizeof lobby.list_req);
            mp_net_srv_ensure();

            /* Without a server, or with a list request still out, the list held is answered. */
            if (srv.stream == NULL || lobby.list_waiting) {
                /* A list request still out is answered when the server's list arrives. */
                if (!lobby.list_waiting) {
                    mp_net_lobby_reply_list();
                }

                return;
            }

            /* Asked again soon after the last list: answered from it. The server takes a party
             * request a second after a short burst, LIST, ADVERT, CREATE and JOIN alike, and
             * drops the rest unanswered (and counts them against the connection); the rac1/rac2
             * multiplayer mod asks every kListMs (3 s) for the same reason. */
            if (lobby.listed_ms != 0 && mp_net_host_ms() - lobby.listed_ms < LIST_MIN_MS) {
                mp_net_lobby_reply_list();
                return;
            }

            lobby.list_waiting = 1;
            lobby.list_ms = lobby.listed_ms = mp_net_host_ms();
            if (srv.login == LOGIN_READY) {
                mp_net_request_list();
            }
            return;
        case LOBBY_GAME_CREATE_REQUEST: /* a party hosted, its settings its advert */
            if (size < sizeof lobby.create_req) {
                put32(reply + M_STATUS, M_SERVER_ERROR);
                break;
            }
            memcpy(lobby.create_req, req, sizeof lobby.create_req);
            memset(lobby.create_req + 0x98, 0, MP_PASSWORD_BYTES);
            advert_from_create(&lobby.own, req);
            lobby.own_valid = 1;
            mp_net_srv_ensure();

            /* Without a game server no party can be hosted, and the game sees a failure. */
            if (srv.stream == NULL) {
                put32(reply + M_STATUS, -987);
                memset(lobby.create_req + 0x78, 0, MP_PASSWORD_BYTES);
                mp_net_party_cancel();
                break;
            }

            lobby.create_echo = 1;
            lobby.create_waiting = 1;
            lobby.create_ms = mp_net_host_ms();
            if (srv.login == LOGIN_READY) {
                mp_net_admission(PARTY_CREATE, lobby.own.name);
            }
            return;
        case LOBBY_GAME_JOIN_REQUEST: { /* own game at once, another's once the server took us in */
            if (size < sizeof lobby.join_req) {
                put32(reply + M_STATUS, M_SERVER_ERROR);
                break;
            }
            const int32_t world = get32(req + 0x28);
            GREF(int32_t, NET_BLOCK + 0x634) = 0;
            memcpy(lobby.join_req, req, sizeof lobby.join_req);

            /* This console's own game is joined at once, as its party already holds it. */
            if (room.in && world == room.world) {
                mp_net_lobby_reply_join(M_SUCCESS, world);
                return;
            }

            mp_net_srv_ensure();
            const listed_game* g = lobby_game(world);

            /* A game no longer listed, or a server that is down, cannot be joined. */
            if (g == NULL || srv.stream == NULL) {
                mp_net_lobby_reply_join(M_GAME_NOT_FOUND, world);
                return;
            }

            if ((!g->policy.revision && g->ad.status >= 2) || g->max > mp_net_max_players()) {
                mp_net_lobby_reply_join(M_GAME_NOT_FOUND, world);
                return;
            }

            lobby.join_waiting = 1;
            lobby.join_ms = mp_net_host_ms();
            snprintf(lobby.join_code, sizeof lobby.join_code, "%s", g->code);
            lobby.join_capacity = g->max;
            lobby.join_revision = g->policy.revision;
            lobby.own = g->ad; /* A successor needs the same listing as the original host. */
            if ((!g->policy.revision && g->players + mp_net_local_players() > g->max)
                || mp_net_local_players() > mp_net_map_seats(mp_net_advert_map(&g->ad))) {
                mp_net_lobby_reply_join(M_GAME_NOT_FOUND, world);
                return;
            }
            if (srv.login == LOGIN_READY) {
                mp_net_admission(PARTY_JOIN, g->code);
            }
            return;
        }
        default:
            /* A list the hub does not implement still needs a terminal record. */
            if (r->list) {
                put32(reply + M_STATUS, M_NO_RESULT);
            }

            break;
    }

    mp_net_lobby_push(r->reply_cls, r->reply_type, reply, r->size);
}
