/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the parts of the online play share (mp_net.c and mp_link.c, mp_packets.c, mp_party.c,
 * mp_cities.c, mp_lobby.c, mp_stats.c, mp_dme.c, mp_netobj.c, mp_standins.c): the constants of the
 * server's protocol and of the Medius lobby, the types, the state more than one part touches and
 * the functions more than one part calls. State that one part alone uses stays in its file.
 *
 * Who owns what (the owner defines it and is the only part that changes its fields, except where
 * a comment below says the packets or the lobby write them):
 *
 * - mp_link.c     `srv`, `hub`, `tx`, `srv_up`, `server_clock`, `net_login`
 * - mp_party.c    `room`
 * - mp_lobby.c    `lobby`, `lobby_queue`, `lobby_queued`
 * - mp_stats.c    `stats`
 * - mp_dme.c      `dme`
 *
 * This header does not include rac3_version.h by name: it is included in angle brackets (below),
 * so that NTSC-U's build, which compiles these files with its own rac3_version.h first on the
 * include path, never finds PAL's beside this header. Every function the game's code calls by its
 * address is named mp_func_<address> and is declared in the generated mp/game_protos.h, not here
 * (NTSC-U's build renames those names in the .c files only). */
#ifndef OPENRAC_RAC3_MP_NET_INTERNAL_H
#define OPENRAC_RAC3_MP_NET_INTERNAL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "mp/game_protos.h"
#include "mp_filters.h"
#include "mp_log.h"
#include "mp_notice.h"
#include "mp_protocol.h"
#include "mp_room.h"
#include "mp_wide.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/transport.h"

/* In angle brackets so that the search skips this folder: NTSC-U's build compiles these files with
 * its own rac3_version.h first on the include path (rac3-ntsc/host), PAL's sits beside this header. */
#include <rac3_version.h>

/* ---- The game's memory this file reads and writes (PAL's; NTSC-U's from rac3_mp_pairs.py) ---- */

/* The game's net state block and DNAS's proxy byte ($gp - 0x1870 in level 39), which no paired
 * instruction forms (rac3_mp_pairs.py, rac3_level_pairs.py): NTSC-U's read from its own code, the
 * resolver writing the hostnames at block + 0x1A2 (PAL 0x001A5E72, NTSC-U 0x001A5FF2) and the DNAS
 * screen reading the byte with $gp 0x00248140; the DNAS screen's state word, which it stores with
 * lui 0x25 and -0x2F40 (PAL) or -0x2E40 (NTSC-U); the PROFILES screen's substate, $gp - 0x4BC. */
#ifdef RAC3_PAL
#define NET_BLOCK 0x001A5CD0u
#define DNAS_PROXY_FLAG 0x00246750u
#define DNAS_STATE 0x0024D0C0u
#define PROFILES_SUBSTATE 0x00247B04u
#else
#define NET_BLOCK 0x001A5E50u
#define DNAS_PROXY_FLAG 0x002468D0u
#define DNAS_STATE 0x0024D1C0u
#define PROFILES_SUBSTATE 0x00247C64u
#endif
#define NET_LOBBY_HANDLE RAC3_MADDR(0x001A30DCu) /* the lobby connection's handle, 0 when none */
#define NET_PROFILES RAC3_MADDR(0x001FC6B0u)     /* the online profiles (8 x 0x1F0) */
#define NET_LOCAL_PLAY (NET_BLOCK + 0x174u)      /* 1 for a game on this console alone */
#define NET_SERVER_IP (NET_BLOCK + 0x182u)       /* the server's IP string in use (32 bytes) */
#define NET_MASTER_IP (NET_BLOCK + 0x2A2u)       /* the master server's IP string */
#define NET_AUSTRALIA_IP (NET_BLOCK + 0x242u)    /* the second server's IP string */
#define NET_TRANSPORT_UP RAC3_MADDR(0x001A2A58u) /* SCE-RT's "network started" word */
#define NET_TRANSPORT_LOCAL_IP (NET_TRANSPORT_UP + 4u) /* SCE-RT's local address (low octet 1st) */

/* ---- The OpenRAC server's protocol (OpenRAC/Server README, "Wire format") ---- */

enum {
    PACKET_HELLO,
    PACKET_PARTY,
    PACKET_CHAT,
    PACKET_DATA,
    PACKET_ERROR,
    PACKET_TIME,
    PACKET_UDP,
    PACKET_RELAY,
    PACKET_REGIONS,
    PACKET_REGISTER,
    PACKET_UI,
    PACKET_HUB,
    PACKET_SERVERS,
    PACKET_ACCOUNT,
    PACKET_STATS,
    PACKET_INTEGRITY,
    PACKET_STATUS, /* The launcher probes a separate TLS connection before login. */
    PACKET_CHAT2,
    PACKET_CARD,
    PACKET_ROSTER,
    PACKET_SECURE_UDP,
    PACKET_VOICE_ROSTER,
    PACKET_RELAY_STATE,
    PACKET_STATE_GENERATION,
    PACKET_PING,
    PACKET_RESULTS,
    PACKET_ROOMS = 26,
    PACKET_WHISPER = 27,
    PACKET_ADMIN = 28,
    PACKET_SANCTION = 29,
    PACKET_INVITE = 30,
    PACKET_REPORT = 31,
    PACKET_MAPS = 32 /* Custom maps (mp_custom_map.c): silent before the server's offer. */
};

enum {
    RESULTS_START,
    RESULTS_CHECKPOINT,
    RESULTS_FINAL,
    RESULTS_SIGNED_RESULT,
    RESULTS_ACK,
    RESULTS_INDEX
};

enum {
    PARTY_CREATE,
    PARTY_JOIN,
    PARTY_LEAVE,
    PARTY_INFO,
    PARTY_JOINED,
    PARTY_LEFT,
    PARTY_END,
    PARTY_FIND,
    PARTY_LIST,
    PARTY_HOST_CHANGED,
    PARTY_RESUME,
    PARTY_KICK,
    PARTY_KICKED,
    PARTY_ADVERT,
    PARTY_SLOTS,
    PARTY_STATE,
    PARTY_LOADING,
    PARTY_CREATE2,
    PARTY_JOIN2,
    PARTY_LIST2,
    PARTY_CHANNEL2,
    PARTY_RESERVED,
    PARTY_ACTION,
    PARTY_RECEIPT,
    PARTY_EVIDENCE,
    PARTY_ROLES
};

/* PACKET_UI's opcodes (OpenRAC/Server README, "Lobby screens"): the lobby screens' description. */
enum {
    UI_GET,
    UI_DESCRIPTION,
    UI_ACTION,
    UI_NOTICE
};

/* The newest schema of a description these menus read (mpui::SCHEMA_VERSION), told with UI_GET. */
#define UI_SCHEMA 3

/* PACKET_SERVERS's opcodes: the hub's live list of game servers, every one then each change. */
enum {
    SERVERS_WATCH,
    SERVERS_ADDED,
    SERVERS_CHANGED,
    SERVERS_REMOVED
};

/* PACKET_STATS's opcodes (between a client and the hub): the game's own ladder rows and career
 * bytes, which the hub keeps per game family without reading them. Each answers one Medius request
 * of the game, one to one (OpenRAC/Server README, "Stats and ladders"). */
enum {
    STATS_TOTALS,
    STATS_LADDER_WRITE,
    STATS_LADDER_READ,
    STATS_LADDER_PAGE,
    STATS_LADDER_POSITION,
    STATS_CAREER_WRITE,
    STATS_CAREER_READ
};

#define LIST_ADVERTS 1
#define FEATURE_KICK 1     /* server removes a session and announces LEFT */
#define FEATURE_REGIONS 16 /* the UDP offer's bit: the server answers PACKET_REGIONS */
#define FEATURE_UI 32      /* the UDP offer's bit: the server answers PACKET_UI */

/* mp_ui_notices.c */

/* Shows `text`, a server's, in a message once the lobby can show one. It is dropped when the
 * session with that server ends before. */
void rac3_mp_ui_notice(const char* text);
/* Before the local setup's update: keeps its `screen` to one player on a map the port has no split-screen program of:
 * takes the press that would join another, and says why. */
void rac3_mp_ui_hold_second_player(gaddr screen);

/* The same for the game's own text number `text`, with the line `detail` under it if there is
 * one. */
void rac3_mp_ui_game_notice(int text);
void rac3_mp_ui_game_notice_detail(int text, const char* detail);

/* Says whether the room took what the player asked for: "Request sent.", or the game's refusal. */
void rac3_mp_ui_action_result(int accepted);

/* Ends the game's wait for a join with its error number `message`. */
void rac3_mp_ui_join_error(int message);

/* Asks for the password of a locked server on the game's keyboard, before the front end is up. */
void rac3_mp_ui_channel_password(void);

/* Called every pump: while `held`, the time that passes does not count for the Medius call the game
 * waits for. */
void rac3_mp_ui_hold_wait(int held);

/* mp_ui_server.c */

/* Forgets the server's texts and limits, and its notices that wait. The next server may give the
 * same session number, so a lost link calls this too. */
void rac3_mp_ui_reset(void);

/* Takes the description a server sent, `size` bytes of JSON. Returns 0 when it is refused. */
int rac3_mp_ui_describe(const char* json, size_t size);

/* Returns how many players a room may hold here: the least of what the server, the disc and
 * `fallback` (below 2 none) allow. */
int rac3_mp_ui_max_players(int fallback);

/* Copies the server's text `n` to `out`: 0 its message of the day, then its announcements. Returns
 * 0 past the last. */
int rac3_mp_ui_news(int n, char* out, size_t size);

/* mp_net.c */

/* Returns this console's session on the game server, 0 without one. */
int32_t rac3_mp_net_session(void);

/* Sends the server the action `key` with `value` and what the player typed for it (NULL or "" for
 * nothing), which a player chose. */
void rac3_mp_net_ui_action(const char* key, int value, const char* text);

void rac3_mp_profile_camera_defaults(gaddr record); /* mp_fixes.c */
/* The staging room's kick, "You have been kicked from the game." (text_get's number, PAL and
 * NTSC-U alike; mp_party.c). */
#define TEXT_KICKED 0x1600
/* The game's words for the port's refusals (text_get's numbers, the same on both discs; the
 * menu walker's port/tools/rac3_text.py lists them): "Connection failed", "Login failed", "Login
 * failed! Please check your account details and try again.", "Account already logged in. Please
 * check your account details and try again." and "Connection timed out. Please try connecting
 * again at a later time." */
#define TEXT_CONNECTION_FAILED 0xF6C
#define TEXT_LOGIN_FAILED 0xF78
#define TEXT_LOGIN_REFUSED 0x128B
#define TEXT_LOGGED_IN 0x1288
#define TEXT_TIMED_OUT 0x1144
/* "CREATE GAME FAILED" (both discs). */
#define TEXT_CREATE_GAME_FAILED 0x12F0
#define FEATURE_KEYS 128   /* The service issues a fresh login challenge over TLS. */
#define FEATURE_SERVERS 64 /* the UDP offer's bit: a hub (log in, the game servers' list) */
#define HUB_DEFAULT_HOST "hub.openrac.dev"
#define HUB_DEFAULT_PORT "7177"
/* A game server that did not take the connection is tried again after this long. */
#define SERVER_RETRY_MS 10000
/* The lobby's requests the server never answers: it drops a request over its rate without a word,
 * and one that went away answers nothing, so the game would wait at "Loading" for ever. After
 * these, the game gets the answer it would get from a refusal (mp_net_lobby_give_up): the list it last
 * had, a game not found, a create or login that failed, the cities known. The game server's list
 * is asked for at most every LIST_MIN_MS. The hub's list is waited for CITIES_WATCH_MS after the
 * watch begins (its servers come one by one). */
#define LIST_MIN_MS 2000
#define LIST_GIVE_UP_MS 4000
#define PARTY_GIVE_UP_MS 8000
#define LOGIN_GIVE_UP_MS 15000
#define CITIES_WATCH_MS 2000
#define CITIES_QUIET_MS 100
#define CITIES_GIVE_UP_MS 5000
#define NEWS_WAIT_MS 2000     /* the announcements wait this long for the server's lobby text */
#define LADDER_VALUES 100     /* a ladder row's values (LOBBY_LADDER_STATS_WRITE_REQUEST's Stats) */
#define CAREER_BYTES 256      /* the career stats (LOBBY_CAREER_STATS_UPLOAD_REQUEST's Stats) */
#define LADDER_PAGE_MAX 32    /* the hub's longest ladder page */
#define STATS_WAITS 16        /* the game's stats requests waiting for the hub */
#define STATS_GIVE_UP_MS 4500 /* a request the hub has not answered: failed (the game waits 5 s) */
/* The stats requests' share of the hub's request budget (HUB_REQUEST_BURST 10, a few left for the
 * rest), and its refill a second (HUB_REQUEST_PER_SECOND). */
#define STATS_BURST 8
#define STATS_PER_SECOND 2
#define RELAY_PROTOCOL 1
#define CLIENT_RESUMES 1 /* A dropped connection can reclaim its seat. */
#define CLIENT_SLOTS 2   /* PACKET_HELLO's client bit: send PARTY_SLOTS (the room's stable slots) */
#define CLIENT_KEEPS_ALIVE                                                                         \
    4                       /* PACKET_HELLO's client bit: this client sends PACKET_TIME every 2 s */
#define CLIENT_EXTENDED 128 /* A u32 after the mod declaration on either connection. */
#define EXT_SECURE_UDP 1
#define EXT_VOICE 2
#define EXT_RELAY_STATE 4
#define EXT_PING 8
#define EXT_RESULTS 16
/* Bit 4 (16) already belongs to signed results, so room policies take bit 5. */
#define EXT_FILTERS 32
/* Structured operator notices (kind and action after the text), game link only, with CLIENT_CHAT. */
#define EXT_NOTICES 64
#define EXT_ROOMS 128
#define EXT_ADMIN 256
#define EXT_INVITES 512
#define EXT_SCORE_PING 0x800
#define EXT_QUICK_MATCH 0x4000
#define OFFER_QUICK_MATCH 128
#define EXT_MODERATOR 0x1000 /* Read MP_MODERATOR in the rosters EXT_ADMIN extends. */
#define EXT_VOICE_MUTE 0x2000
#define EXT_STATE_REPEAT 0x8000 /* Movement datagrams repeat what is not confirmed (mp_repeat.h). */
#define EXT_MAPS 0x10000 /* Custom maps, game link only. Constant, as a resume compares it. */
#define EXT_LATE_JOIN 0x20000 /* Joins a running match its host opened (mp_late.h). */
#define EXT_BOTS 0x40000      /* May bring bots into its room (mp_bot.h). */
#define OFFER_ROOMS 16
#define OFFER_INVITES 32
#define OFFER_RECONNECT 64
#define OFFER_FILTERS 2
#define OFFER_LOCKED 4
#define OFFER_NOTICES 8     /* The final game offer byte's acknowledgement of EXT_NOTICES. */
#define CLIENT_POLICY 32    /* Read the policy commitment after the resume token. */
#define CLIENT_CHAT 64      /* Read the final offer byte after any policy commitment. */
#define CLIENT_INTEGRITY 16 /* Accept server challenges only on the game link. */
#define CLIENT_KEYS 8       /* Signed proofs and unranked guest logins. */
#define OFFER_CHAT 1        /* Bit zero of the final game offer byte. */
#define OFFER_RESUME_BYTES 8
#define OFFER_POLICY_BYTES (2 + 64) /* String length and hexadecimal policy digest. */
#define KEEP_ALIVE_MS 2000          /* active clients also use this interval during loads */
/* The hub drops no quiet client; this keeps routers' state, within its request budget. */
#define HUB_KEEP_ALIVE_MS 30000
/* Both discs share their rooms and stats: at 60 Hz PAL has NTSC-U's timing (pal60.c). Games from
 * before that use rac3-pal-1 and rac3-ntsc-1, and do not see these rooms. */
#define NET_FAMILY "rac3-60-1"
#define NET_VERSION "rac3-online-1"

/* ---- Medius as this game's library sends it (protocol.md, "Lobby") ---- */

#define M_STATUS 0x18 /* every response's StatusCode */
#define M_BODY 0x1C   /* the first field after the status: where a reply's own fields begin */
#define M_SUCCESS 0
#define M_NO_RESULT 1
#define M_GAME_NOT_FOUND (-977)
#define M_LOGIN_FAILED (-995)
#define M_ACCOUNT_NOT_FOUND (-998) /* the login's message 0xF: the hub's ERROR_INVALID_ACCOUNT */
#define M_SERVER_ERROR (-991)      /* message 1: the hub's ERROR_TRY_LATER */
#define M_INVALID_PASSWORD (-978)  /* message 0xA: the hub's ERROR_WRONG_PASSWORD */
#define M_WORLD_LOBBY 2            /* the one channel's world id */
#define M_WORLD_OWN 900            /* this console's own game */
#define M_WORLD_LISTED 1000        /* the first listed game's world id */
#define M_PORT 10075               /* what the connection infos name; nothing connects to it */

/* A request with a reply: the reply's class, type and size, and whether it is a list (its last
 * word EndOfList). The sizes are the library's own (its handlers' results). */
typedef struct {
    uint8_t cls, type, reply_cls, reply_type;
    uint16_t size;
    uint8_t list;
} lobby_reply;

/* ---- Little-endian fields of the game's structs, in host buffers ---- */

/* Writes a 32-bit field at `p`. */
static inline void put32(uint8_t* p, int32_t v) {
    memcpy(p, &v, 4);
}

/* Reads a 32-bit field at `p`. */
static inline int32_t get32(const uint8_t* p) {
    int32_t v;

    memcpy(&v, p, 4);
    return v;
}

/* Writes a 16-bit field at `p`. */
static inline void put16(uint8_t* p, int16_t v) {
    memcpy(p, &v, 2);
}

/* Copies `s` into a text field of `size` bytes, cut to fit and always ending in a zero. */
static inline void put_text(uint8_t* p, const char* s, size_t size) {
    size_t n = 0;

    while (n + 1 < size && s[n]) {
        ++n;
    }

    memcpy(p, s, n);
    memset(p + n, 0, size - n);
}

#define LINK_IN 0x20000
#define LINK_OUT (1024u * 1024u)
#define LINK_FRAME_MAX 65536u

/* HELLO establishes a session. Only the feature offer or LOGGED_IN can admit it. */
enum login_phase {
    LOGIN_OFFER,
    LOGIN_CHALLENGE,
    LOGIN_PROOF,
    LOGIN_GUEST,
    LOGIN_BOT,
    LOGIN_READY
};

/* A connection to the hub or to a game server. */
typedef struct {
    openrac_transport* stream;
    openrac_ticket* ticket;
    const char* failure; /* Static transport message retained after close. */
    char refusal[768];   /* Refusal to keep past the session reset: the port's line, */
    int refusal_text;    /* under the game's text (text_get's number) when not 0. */
    int negotiated;
    char host[254]; /* where it goes, or went */
    int port;
    enum login_phase login;
    int64_t login_ms; /* when HELLO went out, independent of keep-alives */
    int state;        /* 0 not tried, 1 connected and greeted, 2 hello sent, -1 failed */
    int32_t session;
    int32_t account;    /* This peer's confirmed id. A city may be behind the hub's name feed. */
    int verified_index; /* The authenticated peer announced signed-result schema 1. */
    int state_relay;    /* The authenticated offer negotiated movement. */
    int state_repeat;   /* It also negotiated repeats. */
    int filters, locked, unlocking;
    int rooms, invites;                    /* Game link only, negotiated after HELLO. */
    int admin, protocol_min, protocol_max; /* Versioned HELLO reply, game server only. */
    int chat;                              /* Extended offer bit 0 on the game server. */
    int quick_match;                       /* The server marks suitable Quick Match listings. */
    int notices;      /* OFFER_NOTICES: each NOTICE may carry a kind and an action. */
    int features;     /* the UDP offer's bits: which requests the server takes */
    int64_t alive_ms; /* when PACKET_TIME last went */
    uint8_t in[LINK_IN];
    size_t in_len;
    uint8_t out[LINK_OUT];
    size_t out_len, frame;
    int paced;         /* frames go out within the hub's request budget (HUB_REQUEST_BURST) */
    int tokens;        /* frames that may go now */
    int64_t tokens_ms; /* when the last token was added */
    size_t partial;    /* queued prefix protected by a transport retry */
    size_t head;       /* bytes at the front of out: the rest of frames that went out in part */
    int ui_answered;   /* the server answered UI_GET (its lobby screens, or none) */
    int64_t heard_ms;  /* when the server last sent anything, while the game kept pumping */
    int64_t pumped_ms; /* when the game last read the link */
} net_link;

/* Only count silence during active reads. The server applies its own shorter
 * idle limit to clients that negotiated resume support. */
#define SERVER_SILENT_MS 20000
#define PUMP_GAP_MS 1000

/* The best of two initial probes establishes the server offset. Later
 * low-delay samples correct it gradually without rewinding the room clock. */
#define CLOCK_SMOOTHING 20
#define CLOCK_MAX_RTT_MS 350
/* A sample this slow is still usable: the estimator moves only on samples
 * near the best RTT seen. A cap at the settings tolerance above refused half
 * the samples of a 350 ms link and every sample of a slower one. */
#define CLOCK_SAMPLE_RTT_MS 1500
#define CLOCK_LOAD_GAP_MS 250

struct net_server_clock_state {
    int64_t offset, probe, last, best_rtt, rtt;
    unsigned accepted;
    double smoothed; /* the offset before it is rounded to the millisecond */
    int known;
};

/* The list fits the first 32 city bits of the retail channel filter. */
#define NET_CITIES 32

typedef struct {
    int32_t id; /* the hub's number of it, or one of the port's own (mp_net_city_own) */
    char name[64], server[64], host[254];
    int32_t port, players;
    int games, capacity, modes, flags, admins, ping, live;
    char description[193];
} net_city;

struct net_login_state {
    char host[255], port[16]; /* the hub's address, which a listed server with no host shares */
    /* No hub answers: the player's own servers are the cities, and one of them takes the login,
     * whose Medius id stays the same on the next. */
    int hubless, hubless_session;
    int direct; /* OPENRAC_SERVER names a game server, not a hub: played on as before the hub */
    char name[33], requested[17]; /* assigned label and original guest name */
    int32_t account;              /* hub stats account, zero for guests and unnamed players */
    int region;                   /* the region the game server link is to, -1 none */
    int picked;       /* the city the game picked (an index of lobby.regions), -1 none */
    int64_t tried_ms; /* when the game server was last tried */
};

typedef struct {
    const uint8_t* p;
    size_t n;
} reader;

/* The negotiated limit bounds server slots. The guest retains at least
 * eight physical entries, including when a smaller game was requested. */
#define ROOM_MAX RAC3_ROOM_LIMIT
#define GAME_CLIENTS rac3_mp_wide_slots()

typedef struct {
    int32_t id; /* the server's session id */
    char name[33];
    int away, excluded;
    int late;  /* joined the running match, its hero is not here yet (mp_late.h) */
    int kinds; /* accepts the extended DME kind envelope */
    int index; /* the DME client index every member gives it */
} member;

/* Keep the observation windows in step with mp_fixes.c. The port extends the
 * retail turret freshness to one unit message delay. The game still enters its
 * host and player timeout paths at 3 s and 7.2 s on stock builds. */
#define MP_STOCK_FRESH_MS 126
#define MP_RELAY_FRESH_MS 500
#define MP_HOST_SILENT_MS 3000
#define MP_LAG_OUT_MS 7200
#define MP_MAX_EVENT_LEAD_MS 1000

struct integrity_check {
    uint8_t challenge[42]; /* manifest, sample, match and round numbers, nonce */
    int pending, waiting;
};

void mp_net_integrity_receive(reader* r);
int mp_net_integrity_ready(gaddr settings);
int rac3_mp_fix_flags(void);

/* The server assigns a match id and changes the epoch on each host election. */
struct result_request {
    uint8_t id[16];
    int32_t host, epoch, sequence;
    int width;
    int64_t next_ms;
};

void mp_net_results_start(reader frame);
void mp_net_results_tick(void);
void mp_net_results_end(
    int flags, const uint8_t* packet, size_t length, const uint8_t* wide, size_t extra
);

struct net_room_state {
    struct result_request results;
    int in; /* in a party */
    char code[8];
    int32_t host;
    member m[ROOM_MAX];
    int count, capacity;
    int32_t world, epoch, former_host;
    int started, controls, loading;
    int open;   /* this console hosts a running match that takes new players (mp_late.h) */
    int played; /* the started match's map was loaded (mp_net_party_frame) */
    struct integrity_check integrity;
    int64_t next_advert;
    int advert_due;
    int64_t origin;
};

/* A Medius reply waiting for the next MediusUpdate: [class][type][struct]. */
#define LOBBY_QUEUE 96
#define LOBBY_REPLY_MAX 0x420

struct net_lobby_queue_state {
    uint16_t len;
    uint8_t bytes[LOBBY_REPLY_MAX];
};

/* The lobby's two Medius player lists each have eight native rows. */
#define MEDIUS_PLAYERS 8

typedef struct {
    int count;
    int32_t account[MEDIUS_PLAYERS];
    char name[MEDIUS_PLAYERS][RAC3_ROOM_NAME];
} lobby_roster;

/* The settings a game is listed with: the server keeps them as the party's advert, opaque to it. */
typedef struct {
    int32_t min_players, max_players, level, skill, rules, field1, field2, field3, status,
        host_type;
    char name[64];
    uint8_t stats[256];
    lobby_roster roster;
} game_advert;

typedef struct {
    char code[8];
    char host[33];
    int players, max;
    int32_t world;
    mp_listing policy;
    game_advert ad;
} listed_game;

struct net_lobby_state {
    int connected; /* MediusConnect said yes */
    int32_t connect_cb, connect_ud;
    int connect_due;   /* the connect callback is called at the next update */
    char name[33];     /* the account name logged in with */
    uint8_t login[21]; /* Only the Medius MessageID is echoed. */
    int login_waiting;
    uint8_t list_req[0x1A];
    int list_waiting;
    uint8_t create_req[0xD4];
    int create_waiting, create_echo;
    int create_trusted; /* the waiting CREATE2 asked for trusted players only */
    uint8_t join_req[0xC4];
    int join_waiting;
    char join_code[8];
    int join_capacity;
    int32_t join_revision;
    uint8_t channel_req[0x4C];
    int channel_waiting;
    int64_t channel_ms;
    listed_game games[32];
    int games_count;
    game_advert own; /* this console's game: LOBBY_GAME_CREATE_REQUEST, each LOBBY_GAME_REPORT */
    uint8_t locations_req[0x26];
    int locations_waiting;

    /* The game servers the hub lists, one city each: NAME its region code (or, from a game
     * server before the hub, its region's name), SERVER its own name (empty: none). */
    net_city regions[NET_CITIES];

    int regions_count;
    int city, city_count;
    int32_t city_ids[NET_CITIES]; /* stable server ID per LocationID minus 40 */
    /* The LocationID of the city whose channels the game last asked for (its channel filter), 0
     * none: the lobby channel is named after it (lobby_channel_name). */
    int channel_city;
    int watching;       /* SERVERS_WATCH sent on this hub link: the list stays current */
    int64_t watched_ms; /* watch start or most recent addition */
    int own_valid;
    /* When each waiting request went (mp_net_lobby_give_up), and when the game server was last asked for
     * its list (LIST_MIN_MS). */
    int64_t login_ms, list_ms, create_ms, join_ms, locations_ms, listed_ms;
    int no_cities_told;     /* the player was told that the hub lists no game server */
    uint8_t news_req[0x2C]; /* LOBBY_NEWS_REQUEST (or ALL_NEWS), waiting for the server's text */
    int news_type, news_waiting;
    int64_t news_ms;
};

/* The longest city text, in characters: what one line of the city select fits (a longer one wraps
 * onto the next city's line), and what the news and the log give it. */
#define NET_CITY_TEXT 23
#define NET_CITY_LONG_TEXT 47

/* The largest stats request kept: the ladder row's write, the body and its 100 values (LOBBY_LADDER_STATS_WRITE_REQUEST). */
#define STATS_REQUEST_MAX (M_BODY + 4 * LADDER_VALUES)

/* A login without the hub and a direct server both use the verified columns. */
enum stats_source {
    STATS_NONE,
    STATS_RETAIL,
    STATS_VERIFIED,
    STATS_SELECTED
};

/* The game's ladder and career requests go to the hub once logged in there (STATS_*); their
 * replies wait for its answers. The hub takes a few requests a second from a client and drops the
 * rest unanswered, so they go out within its budget, and what the hub already has (the row and the
 * bytes this console wrote or read last) is answered here. */
typedef struct {
    int op;                   /* STATS_* */
    int sent;                 /* gone to the hub, else waiting for the budget */
    int cls, type;            /* class zero reads belong to the port, with type 1 for clan pages */
    unsigned generation;      /* login that issued this read */
    enum stats_source source; /* do not mix verified and retail replies */
    int32_t account;
    int64_t since_ms;
    size_t size;
    uint8_t req[STATS_REQUEST_MAX];
} stats_request;

struct net_stats_state {
    unsigned generation; /* changes on login and logout, even for the same account */
    stats_request wait[STATS_WAITS];
    int count;
    double budget;
    int64_t budget_ms;
    uint8_t career[CAREER_BYTES]; /* this account's career bytes, once read or written */
    int career_known;
    int profile; /* 1 local career, 0 legacy, -1 failed to open the profile. */
    uint8_t ladder[4 * LADDER_VALUES]; /* this account's ladder row as last written */
    int ladder_known;
};

/* A member's id as the game knows it. Logged in at a hub, the game was told that its own id is the
 * hub's account or guest id (mp_net_lobby_reply_login), while the party names its members by their game server
 * sessions: this console's member is the account, or its staging room would not find it, and the
 * others' sessions are moved past the accounts' ids, so that none is taken for this console's.
 * Played on a game server named directly, every id is a session's, the game's own too. */
#define MEMBER_SESSION_IDS 0x40000000

/* The largest packet DME's receive path takes: the buffer the port gives the game's handlers. */
#define DME_PACKET_MAX 0x600
#define STATE_BODY_MAX (1200 - 22 - 16) /* Secure datagram minus header and tag. */
#define RELAY_MAX 2048                  /* includes the kind byte for non-room frames */

static inline int mp_net_relay_size(int kind, size_t length) {
    return kind == RELAY_ROOM_PACKET || kind == RELAY_TYPED ? length <= DME_PACKET_MAX
                                                            : length < RELAY_MAX;
}

static inline int mp_net_host_only(int kind) {
    return kind == RELAY_OBJECT_WIDE || kind == RELAY_MATCH_END_WIDE || kind == RELAY_ROOM_STATE
           || kind == RELAY_WORLD;
}

#define CONN_MY_INDEX 0x404
#define CONN_HOST_INDEX 0x408

/* The relay and membership events share a single game-thread FIFO. The socket stops
 * consuming frames at this byte limit, leaving the rest in TCP until DME makes progress. */
#define DME_QUEUE_BYTES (1024u * 1024u)

typedef struct net_event {
    struct net_event* next;
    int64_t since;
    int32_t from;
    int party, kind, flags, channel, key;
    uint32_t state_generation, state_sequence;
    size_t len;
    uint8_t bytes[];
} net_event;

/* One sender spans both paths and both local seats. Its packets of an older generation are taken
 * until its first of a newer one, so a join or a leave loses nothing in flight. */
struct state_window {
    int32_t from; /* The session the window belongs to. */
    uint32_t generation;
    int64_t heard_ms; /* When its last new packet came. */
    uint64_t seen;
    uint32_t high, latest[3]; /* The two local players and the events between them. */
    unsigned locals;
    uint8_t number[2]; /* The game's own number of each local player's newest packet, */
    unsigned numbered; /* for those that sent one. */
};

struct net_dme_state {
    gaddr conn; /* the room's connection, in the game's memory */
    gaddr args; /* the callbacks' argument blocks */
    gaddr buf;  /* a received packet, for DME's receive path */
    int connected, joined, join_due, error;
    int heroes_ready, held_start;
    int playing; /* The match on this map has started here. */

    /* The next host frame after an extended score block must be its
     * channel 5 end. Scoped to one match of this DME generation. */
    struct {
        int32_t from;
        int overlay, width;
        uint8_t data[(RAC3_ROOM_MAX - 8) * 9];
    } scores;

    uint32_t state_generation, state_sequence;
    uint32_t state_first;     /* The generation this console's match started with. */
    int fair_activity;        /* The server explicitly requested idle summaries. */
    uint32_t fair_generation; /* Zero until this room negotiates observations. */
    struct state_window movement[ROOM_MAX];
    int one_way; /* The last movement went over UDP that is answered, or over TCP only. */
    int sender;  /* The DME client whose message the game handles now, -1 outside of one. */
    unsigned state_drops;

    /* Movement of this session: arrived twice, saved by a repeat, never arrived. */
    unsigned state_doubles, state_repaired, state_lost;

    unsigned events_first; /* Events whose copy on UDP came before them. */
    int64_t retry_players;
    uint32_t generation;             /* changes at the party boundary, never on an overlay load */
    int32_t player_object[ROOM_MAX]; /* ClientInfo.playerObject, indexed by DME client. */
    int32_t cb_joined, cb_client, cb_host;
    int reported[ROOM_MAX]; /* the members the game was told of, by index */

    net_event *first, *last;
    size_t bytes;
    unsigned queued, high_water, drops, delivered;
    unsigned dropped_channel[256], received[256], sent[256], dispatched[256];
    int32_t retired[ROOM_MAX];
    unsigned retired_next;
};

/* ================================ Shared state ================================ */

/* mp_link.c. The game server's link (the lobby's games and the rooms) and the hub's (the login,
 * the city list, the stats). The heartbeat shares the socket only. */
extern net_link srv, hub;

/* The link the frame being written goes to: `srv`, unless mp_net_hub_begin began it. */
extern net_link* tx;

/* The server's clock less the host's, which every console of a room reads the room's time from. */
extern struct net_server_clock_state server_clock;

/* The game server's link as mp_net_pump last saw it: 0 closed, 1 open, 2 open and greeted. */
extern int srv_up;

/* The login: the hub's address, the player's public name, the city the game picked. */
extern struct net_login_state net_login;

/* mp_party.c. The party this console is in, as the server last said. */
extern struct net_room_state room;

/* mp_lobby.c. The Medius replies waiting for the next MediusUpdate, and how many there are. */
extern struct net_lobby_queue_state lobby_queue[LOBBY_QUEUE];
extern int lobby_queued;

/* The lobby's state: the login, the city list, the game list, the requests waiting for the server. */
extern struct net_lobby_state lobby;

/* mp_stats.c. The game's stats requests waiting for the hub, and what it already has. */
extern struct net_stats_state stats;

/* mp_dme.c. The game's DME connection and the messages waiting for its receive path. */
extern struct net_dme_state dme;

/* ================================ Shared functions ================================ */

/* The admin parser replaces complete snapshots on the game thread. */
int mp_admin_packet(int packet, reader body);
void mp_admin_invalid_relay(int32_t from, int channel);
void mp_admin_reset(void);
void mp_filters_capture(int packet, reader body);
void mp_filters_evidence(void);

/* mp_filters.c */
/* Queue a card update for the launcher's next visible poll. */
void mp_filters_activity(int platform, int input, const char* label);
int mp_filters_admit(int op, const char* label, int locals);
void mp_filters_packet(int op, reader body);
int mp_filters_replayed(int32_t sender, int32_t message);
void mp_filters_delivered(int32_t sender, int32_t message);
int mp_filters_open(const mp_listing* policy, int capacity);
void mp_net_admission(int op, const char* label);
void mp_net_request_list(void);
void mp_match_packet(reader body);
void mp_match_listed(void);
void mp_match_tick(void);
void mp_connection_tick(void);
void mp_connection_reply(reader body);
void mp_match_close(void);
int mp_match_creating(void);
int mp_match_finish(int success);
const listed_game* mp_match_game(int32_t world);
int mp_filters_show(const mp_listing* policy, int capacity);
int mp_filters_validate(reader body);
void mp_filters_reset(void);
void mp_filters_logout(void);
void mp_net_lobby_reply_channel(int status);
void mp_net_lobby_channel(void);

/* mp_resume.c owns the endpoint, token and retry budget. */
void mp_resume_clear(void);
void mp_resume_endpoint(const char* host, const char* port);
int mp_resume_hello(int32_t id);
/* A temporary greeting must not clear the held player's voice restriction. */
void mp_resume_repeats(void);
int mp_resume_repeating(void);
void mp_resume_delivered(uint32_t count);
int mp_resume_temporary(void);
int mp_resume_offer(reader body, int offered);
int mp_resume_drop(void);
int mp_resume_pump(void);
int mp_resume_allows(int packet, int op);
int mp_resume_active(void);
int mp_resume_snapshot(void);
void mp_resume_complete(int party);
void mp_reconnect_cancel(void);
void mp_net_drop_queue(void);

/* mp_link.c */

/* Returns nonzero when OPENRAC_RAC3_NET_LOG asks for every lobby message and room packet logged. */
int mp_net_log(void);
/* Send a native room message to a session, or broadcast to target zero. */
void rac3_mp_net_slot_update(int local, int team, int skin, int state, gaddr name, gaddr clan);
void rac3_mp_net_room_send(int32_t target, int kind, const uint8_t* bytes, int length);
/* Sends a hit claim (mp_hits.h) to the target's session. */
void mp_net_send_claim(int32_t target, const uint8_t* claim, size_t length);
/* Sends the first ticks of a movement packet (mp_playback.c) to everyone who can use them. A `spare`
 * one only makes them come sooner, and a busy line does without. Returns whether it went out. */
int mp_net_send_part(const uint8_t* packet, size_t length, int spare);

/* Returns the host's steady clock in milliseconds (PACKET_TIME, the room's clock, every wait). */
int64_t mp_net_host_ms(void);

/* Returns the host's steady clock in nanoseconds (the lobby screens' and timer 0's clocks). */
int64_t mp_net_host_ns(void);

/* Starts a frame to `tx` with packet `id` and `opcode` (none when negative). */
void mp_net_srv_begin(int id, int opcode);

/* Starts a frame to the hub; mp_net_srv_end sends it. */
void mp_net_hub_begin(int id, int opcode);

/* Writes a word of a relay header, which is in network byte order. */
static inline void state_word(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}

/* Append a byte, a big-endian 32-bit or 64-bit field, bytes or a string to the frame being written. */
void mp_net_srv_u8(int v);
void mp_net_srv_i32(int32_t v);
void mp_net_srv_i64(int32_t v);
void mp_net_srv_bytes(const void* p, size_t n);
void mp_net_srv_text(const char* s);

/* Queues the completed frame for the next tick. */
void mp_net_srv_end(void);

/* Returns whether the send buffer takes a frame of `n` more bytes. */
int mp_net_srv_room(size_t n);

/* Closes a link's socket and marks it failed; mp_net_srv_close closes the game server's on purpose. */
void mp_net_link_close(net_link* l);
/* Keep the server connection alive across a blocking overlay load. */
void mp_net_heartbeat_start(void);
/* A generation ended. Finish any partial TIME frame on this socket. */
void mp_net_heartbeat_pause(void);
void mp_net_latency_sample(int client, int milliseconds);
void mp_net_srv_close(void);

/* Read while excluding the blocking-load worker from the TLS context. */
int mp_net_link_read(net_link* l);

/* Sends what a link has queued, as far as the socket (and a paced link's budget) takes it. */
void mp_net_link_flush(net_link* l);

/* Connects a link to `host`:`port` and says hello under `name`. */
int mp_net_link_open(net_link* l, const char* host, const char* port, const char* name);

/* Connects to the hub (or, when OPENRAC_SERVER names a game server, to it) as `name`. */
int mp_net_hub_open(const char* name);
int mp_net_srv_open(const char* name);

/* Read a byte, a big-endian 32-bit or 16-bit field or a string from a frame. */
int mp_net_rd_u8(reader* r);
int32_t mp_net_rd_i32(reader* r);
int mp_net_rd_u16(reader* r);
int mp_net_field(reader* r, char* out, size_t capacity);
void mp_net_rd_text(reader* r, char* out, size_t size);
void mp_net_notice(reader* r); /* mp_packets.c: UI NOTICE, text and any structured trailer */

/* mp_dme.c */

/* Hands the game a room packet of `length` bytes, class and channel first, as if client `client`
 * had sent it now (mp_world.c). */
void mp_net_dme_replay(int client, const uint8_t* bytes, size_t length);

/* mp_party.c */

/* Return the room's member with a session id or a DME client index, or NULL. */
member* mp_net_room_member(int32_t id);
void mp_net_player_label(int32_t id, const char* label);
member* mp_net_room_member_at(int index);

/* Returns the DME client index of the member with session id `id`, or -1. */
int mp_net_room_index_of(int32_t id);

/* Returns a member's id as the game knows it. */
int32_t mp_net_member_game_id(const member* m);

/* Leaves the room (the party ended, or its link was lost). */
void mp_net_party_gone(void);
/* Effective wire capacity and the state advertised by the elected host. */
int mp_net_max_players(void);
int mp_net_width(void);
/* Returns how many players on this console play, 1 or 2: in a room its own count, before it the
 * count the player chose. */
int mp_net_local_players(void);
/* The same for a request to enter a game, which keeps the count, and the count kept: the server
 * holds that many seats, whatever the player chooses meanwhile. */
int mp_net_ask_players(void);
int mp_net_admitted_players(void);
/* Returns how many players of this console fit on the map `map` (0 to 9, any other: 2): the port
 * has no split-screen program of two of PAL's maps. */
int mp_net_map_seats(int map);
/* Returns the map an advert names, 0 to 9, or -1 when it names none. */
int mp_net_advert_map(const game_advert* ad);
void mp_net_party_frame(void);
/* Tells the server who may host next, when this console hosts. */
void mp_net_party_successors(void);
void mp_net_loading(int active);
void mp_net_party_clock_ready(void);
int mp_net_clock_reply(reader r, int64_t now);
int mp_net_party_ready(void);
int mp_net_match_locked(void);
/* Discard a refused or timed-out initial roster, including early room traffic. */
void mp_net_party_cancel(void);
void mp_net_party_cancel_match(void);
/* Voluntary leave also tells the server. */
void mp_net_party_leave(void);
/* End the guest connection and invalidate the callbacks, even during a pending join. */
void mp_net_dme_end(int error);
/* The room ends unplanned: if a match runs, this console's players play on offline (mp_dme.c). */
void mp_net_dme_keep_players(void);
/* Close a partial wide end on host, round or generation changes. */
void mp_net_scores_clear(void);
/* Destroy live objects while callbacks can still look up their guest records. */
void mp_net_obj_reset(void);
void mp_net_obj_end_match(void);
/* Retire one client's creations, retaining persistent objects for the host. */
void mp_net_obj_depart(int client, int32_t session);
/* Retry map attachment and return whether every admitted slot has its hero. */
int mp_net_obj_reconcile(void);
/* Base of the current map's hero pointer array, or zero outside an online map. */
gaddr mp_net_map_players(void);
/* The loaded map's player of a slot, or 0. */
gaddr mp_net_map_player(int slot);

/* Applies a PACKET_PARTY frame to the room. */
void mp_net_on_party(reader* r);

/* mp_cities.c */

/* Writes city `k` as the game shows it, at most `max` characters, into `out`. */
void mp_net_city_text(int k, int max, char* out, size_t size);

/* The longest address with its port, brackets and end. */
#define MP_ADDRESS_BYTES 264

/* Returns the address of `city`: the hub's own when the hub gave none. */
const char* mp_net_city_host(const net_city* city);

/* The ids of the cities that come from the player's list, far above the hub's own. */
#define OWN_CITY_FIRST 0x40000000

/* The region of `city`, "" when it only says that nobody set one. */
const char* mp_net_city_region(const net_city* city);

/* Whether `city` comes from the player's list and not from the hub's. */
int mp_net_city_own(const net_city* city);

/* Writes "host:port", "[v6]:port" for an IPv6 address. */
void mp_net_address(char out[MP_ADDRESS_BYTES], const char* host, int port);

/* Whether `host` is one of OpenRAC's own. */
int mp_net_official(const char* host);

/* Writes how the menus call the server that calls itself `name`. */
void mp_net_server_name(const char* host, int port, const char* name, char out[64]);

/* The city at this address, the one to begin with (0 in an empty list), and how many the hub lists.
 * -1 for none. */
int mp_net_city_at(const char* host, int port);
int mp_net_first_city(void);
int mp_net_hub_cities(void);

/* Adds the player's servers to the cities, those with accepted rules too when `all`. */
void mp_net_own_cities(int all);

/* The hub lists the player's own server at this address as its `id`: returns the city that is now
 * the hub's, -1 when there is none. The other way round, returns 1 when the city `k`, which the hub
 * lists no more, stays as the player's. */
int mp_net_adopt_city(int32_t id, const char* host, int port);
int mp_net_keep_city(int k);

/* Takes the city `k` off the list, and leaves it. */
void mp_net_remove_city(int k);

/* Reads the digest of the rules, "" for none, from what follows a server's offer. Returns 0 when
 * that is broken. */
int mp_net_offer_policy(reader offer, char policy[65]);

/* mp_servers.c */
int mp_server_details(net_city* city, reader body);
void mp_servers_tick(void);
void mp_servers_close(void);
void mp_server_seen(uint64_t account);

/* mp_link.c: splits "host", "host:port" or "[v6]:port". A part left out keeps what is there.
 * Returns 0 for text that names no server. */
int mp_net_split_address(
    const char* text, char* host, size_t host_size, char* port, size_t port_size
);

/* Logs in at the player's own servers when the hub cannot be reached. Returns 0 when there are
 * none. */
int mp_net_hubless_open(void);

/* Assign stable LocationIDs to a new snapshot. */
void mp_net_city_snapshot(void);
int mp_net_city_slot(int k);

/* mp_lobby.c */

/* Returns whether this console is logged in at a hub. */
int mp_net_hub_logged_in(void);

/* The local Medius id must match this console's party row even without a stats account. */
int32_t mp_net_login_id(void);

/* Send requests that arrived during this city's login. */
void mp_net_lobby_ready(void);

/* Connects the game server of the city picked, once logged in at the hub. */
void mp_net_srv_ensure(void);

/* Queues a Medius reply of class `cls` and type `type` for the next MediusUpdate. */
void mp_net_lobby_dispatch(gaddr buf);
void mp_net_lobby_push(int cls, int type, const uint8_t* body, size_t size);

/* Returns the table row for a request of `cls` and `type`, or NULL for one that has no reply. */
const lobby_reply* mp_net_lobby_reply_of(int cls, int type);

/* Begins a reply to `req`: its id echoed, `status` set, the rest zero. */
void mp_net_lobby_start(uint8_t* reply, const lobby_reply* r, const uint8_t* req, int32_t status);

/* Goes to the city of `k`, an index of lobby.regions: its game server is connected, and the next
 * login goes there too. Returns 0 in a room and for no such city. */
int mp_net_city_enter(int k);

/* How many players this console brings to the game the front end creates; 0 again after it, when
 * the CREATE page's spinner counts. */
void mp_net_create_seats(int seats);

/* Brings the CREATE page's players spinner up to date. */
void mp_net_create_page_sync(void);

/* Reads a game's advert of `n` bytes from `r` into `a`; 0 when it is short or of another version. */
int mp_net_advert_read(game_advert* a, reader* r, size_t n);

/* Sends this console's game settings to the server as its party's advert. */
void mp_net_lobby_send_advert(void);
void mp_net_lobby_refresh_advert(void);

/* Discard cached rows and descriptions when the endpoint changes. */
void mp_net_lobby_forget_server(void);

/* Answer the game's waiting requests: the login, the city list, the game list, a join, a refused
 * create, the news. */
void mp_net_lobby_reply_login(int32_t status);
void mp_net_lobby_reply_locations(void);
void mp_net_lobby_reply_list(void);
void mp_net_lobby_reply_join(int32_t status, int32_t world);
void mp_net_lobby_reply_create_failed(void);
void mp_net_lobby_reply_news(void);

/* Answers the requests that waited too long for the server (all of them when it is gone). */
void mp_net_lobby_give_up(int server_gone);

/* Takes one request of the game's Medius library. */
void mp_net_lobby_request(int cls, int type, const uint8_t* req, size_t size);

/* mp_stats.c */

/* Return the active ranking source and the account it knows, or zero for a guest. */
enum stats_source mp_net_stats_source(int32_t* account);

/* mp_front_records.c takes only class zero ladder replies. NULL means no answer. */
void mp_front_stats_reply(const stats_request* request, reader* answer);

/* Sends what the hub's budget allows and fails what waited too long. */
void mp_net_stats_pump(void);
void mp_net_profile_load(int32_t account, int migrate);

/* Queues a stats request for the hub (`cls` 0: the port's own read). */
void mp_net_stats_ask(int op, int cls, int type, const uint8_t* req, size_t size, int32_t account);

/* Takes the hub's answer of opcode `op`, or its refusal. */
void mp_net_stats_answer(int op, reader* r);
void mp_net_stats_refused(int reason);

/* Takes one of the game's ladder or career requests; returns 1 when the hub will answer it. */
int mp_net_stats_request_from_game(int cls, int type, const uint8_t* req, size_t size);

/* Fails every request waiting for the hub. */
void mp_net_stats_forget(void);

/* mp_dme.c */

/* Writes this console's index, the host's index and the room's width into the game's connection. */
void mp_net_dme_conn_refresh(void);

/* Calls one of the game's session callbacks with an argument block. */
void mp_net_dme_callback(int32_t fn, int32_t w0, int32_t w4, int32_t w8);

/* Tells the game which members came into or went from the session. */
void mp_net_dme_report_members(void);
/* A member is gone. What it sent and still waits here is dropped. */
void mp_net_dme_retire(int32_t id);
/* Accept a party or relay frame, or return zero to retain the frame for the next pump. */
int mp_net_enqueue(int packet, reader r);
void mp_net_drain_state(void);
/* Account for a rejected room message at the validation site. */
void mp_net_drop(int32_t from, int kind, int channel, const char* reason);
void mp_net_obj_host(int32_t old_host);
/* Remove a wholly unsent, superseded state packet from the server link. */
void mp_net_replace_outgoing(int32_t target, int flags, const uint8_t* data, size_t length);
/* Process the ordered prefix that does not require a joined guest. */
void mp_net_admit(void);
/* Run the guest update after a Medius or DME network pump. */
int mp_net_dme_step(void);

/* Sends one message of the game's through the room. */
int mp_net_dme_send_one(int flags, int dest, int cls, int id, int len, int data);

/* mp_netobj.c */

/* The complete native creation contract, including name and type. */
int mp_net_obj_create(
    gaddr id_out,
    int ownership,
    int state,
    int delay,
    int flags,
    int field30,
    int mode,
    gaddr initial,
    gaddr name,
    int type
);

/* Sends the objects this console owns that changed. */
void mp_net_obj_send_changes(void);

/* Sends every object this console owns to the member `session`. */
void mp_net_obj_send_all_to(int32_t session);

/* Applies a net object packet of `kind` from the room. */
int mp_net_obj_receive(int kind, int32_t from, reader* r);

/* Local account and guest blocks, also applied while an update is in flight. */
int mp_contacts_blocked(int32_t session, uint64_t account);
void mp_contacts_close(void);

/* mp_chat.c */
void mp_chat_open(void);
void mp_chat_close(void);
void mp_chat_logout(void);
void mp_chat_tick(void);
void mp_chat_receive(int packet, reader body);
int mp_chat_check(const uint8_t* field, char text[129]);
void mp_chat_request(const uint8_t* req, size_t size);
int mp_chat_population(void);
void mp_chat_channel_player(int index, char name[32], int32_t* id);
void mp_chat_name(char* dest, size_t size, const char* name);

/* Reliable team markers use the chat roster, independently of the voice subscription. */
void mp_ping_receive(reader body);
void mp_ping_tick(void);
void mp_ping_clear(void);
void mp_ping_forget(int32_t session, int local);

/* mp_packets.c */

/* Runs everything that waits for a frame of the game: the servers' packets, the lobby's callbacks. */
void mp_net_pump(void);

#endif
