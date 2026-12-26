/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Standalone network core regression test. Compile this file alone with the PAL
 * game's include paths and -ffunction-sections -fdata-sections. Link with
 * -Wl,-dead_strip on macOS or -Wl,--gc-sections -lm -pthread on Linux.
 * Include the implementations to exercise their private queues without adding
 * test entry points to either game library. No disc or server is required.
 */
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* The core does not link a guest executable. Declare only the original entry
 * points called by the wrappers under test. Unreachable disc calls fail the test. */
#define OPENRAC_MP_GAME_PROTOS_H
#include <stdint.h>
#include <stdlib.h>
int mp_func_L39_00699838__game(int);
int mp_func_0016EE30__game(int, int, int);
int mp_func_0016EEB0__game(int, int, int, int);
int mp_func_L39_006C45C8__game(int, int, int);
int mp_func_L39_006C46F0__game(int, int);
int mp_func_L39_006C4788__game(int, int);
int mp_func_L39_006D4ED8__game(int, int, int, int, int, int, int);
#define MP_MAP(                                                                                    \
    m,                                                                                             \
    vif0,                                                                                          \
    wad,                                                                                           \
    glow1,                                                                                         \
    glow2,                                                                                         \
    effect2,                                                                                       \
    tfrag,                                                                                         \
    ties,                                                                                          \
    shrubs,                                                                                        \
    mobys,                                                                                         \
    draw_side,                                                                                     \
    textures,                                                                                      \
    anim_chain,                                                                                    \
    tfrag_light,                                                                                   \
    tfrag_gifs,                                                                                    \
    tie_colours,                                                                                   \
    tie_gifs,                                                                                      \
    shrub_light,                                                                                   \
    shrub_gifs,                                                                                    \
    moby_gifs,                                                                                     \
    sky,                                                                                           \
    particles,                                                                                     \
    quad,                                                                                          \
    layout,                                                                                        \
    coll,                                                                                          \
    rate,                                                                                          \
    list_init,                                                                                     \
    list_swap                                                                                      \
)                                                                                                  \
    int mp_func_L##m##_##coll(int, int, int, int, int);
#include "../game/rac3-pal/host/mp_maps.h"

/* Every name and chat string in the online handlers must be a value in a literal format. */
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wformat-nonliteral"

/* mp_playback.c has a test of its own. */
void rac3_mp_playback_own_send(uint8_t* packet, size_t length) {
    (void)packet;
    (void)length;
}

void rac3_mp_playback_receive(int client, uint8_t* packet, size_t length) {
    (void)client;
    (void)packet;
    (void)length;
}

void rac3_mp_playback_received(void) {}

#include "../game/rac3-pal/host/mp_admin.c"
#include "../game/rac3-pal/host/mp_chat.c"
#include "../game/rac3-pal/host/mp_connection.c"
#include "../game/rac3-pal/host/mp_contacts.c"
/* The game compiles the city formatter without -Wshadow. Its local room
 * (space left in a title) shares a name with the network's room. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#include "../game/rac3-pal/host/mp_cities.c"
#pragma GCC diagnostic pop
#include "../game/rac3-pal/host/mp_custom_map.c"
#include "../game/rac3-pal/host/mp_dme.c"
#include "../game/rac3-pal/host/mp_filters.c"

/* Keep the observation module's file-local names out of the filter declarations. */
#include "../game/rac3-pal/host/mp_fairplay.c"
#include "../game/rac3-pal/host/mp_hits.c"
#include "../game/rac3-pal/host/mp_integrity.c"
#include "../game/rac3-pal/host/mp_late.c"
#include "../game/rac3-pal/host/mp_link.c"
#include "../game/rac3-pal/host/mp_lobby.c"
#include "../game/rac3-pal/host/mp_map_tables.c"
#include "../game/rac3-pal/host/mp_match.c"
#include "../game/rac3-pal/host/mp_net.c"
#include "../game/rac3-pal/host/mp_netobj.c"
#include "../game/rac3-pal/host/mp_packets.c"
#include "../game/rac3-pal/host/mp_party.c"
#include "../game/rac3-pal/host/mp_ping.c"
#include "../game/rac3-pal/host/mp_repeat.c"
#include "../game/rac3-pal/host/mp_replay.c"
#include "../game/rac3-pal/host/mp_results.c"
#include "../game/rac3-pal/host/mp_resume.c"
#include "../game/rac3-pal/host/mp_room.c"
#include "../game/rac3-pal/host/mp_servers.c"
#include "../game/rac3-pal/host/mp_stats.c"
#include "../game/rac3-pal/host/mp_text.c"
#include "../game/rac3-pal/host/mp_validate.c"
#include "../game/rac3-pal/host/mp_world.c"
#pragma GCC diagnostic pop

/* A local stream with an explicit retry, independent of the TLS loopback test. */
struct openrac_transport {
    int socket, blocked, plain;
};

int openrac_transport_write(openrac_transport* stream, const uint8_t* data, size_t size) {
    return stream->blocked == 1 ? -1 : (int)send(stream->socket, data, size, 0);
}

int openrac_transport_read(openrac_transport* stream, uint8_t* data, size_t size) {
    if (stream->socket >= 0 && stream->blocked == 2) {
        return (int)recv(stream->socket, data, size > 3 ? 3 : size, 0);
    }

    return -1;
}

void openrac_transport_forget(openrac_ticket** ticket) {
    assert(!*ticket);
}

const char* openrac_transport_error(const openrac_transport* stream) {
    (void)stream;
    return NULL;
}

const char* openrac_transport_protocol(const openrac_transport* stream) {
    return stream->plain ? "plain" : "TLS";
}

void openrac_transport_close(openrac_transport* stream) {
    if (stream->socket >= 0) {
        close(stream->socket);
    }
}

int openrac_transport_secure(const openrac_transport* stream) {
    return !stream->plain;
}

const char* openrac_transport_certificate(const openrac_transport* stream) {
    return stream->plain ? NULL : "leaf";
}

/* The online menus: whether they are up, and the players on this console chosen there. */
static int test_front, test_seats = 1;

int rac3_front_shown(void) {
    return test_front;
}

int rac3_front_seats(void) {
    return test_seats;
}

/* The disc's table of two-byte letters, with one of them. */
const uint16_t* rac3_front_letters(void) {
    static const uint16_t letters[256] = {[0xE9] = 0x8011};

    return letters;
}

static char peer_key[65];

void openrac_transport_expect_key(openrac_transport* stream, const char* key) {
    assert(!stream->plain);
    memcpy(peer_key, key, sizeof peer_key);
}

const char* openrac_transport_peer_key(const openrac_transport* stream) {
    return stream->plain ? NULL : peer_key;
}

/* Not a digest: only a different text for a different input. */
int openrac_transport_hash(const void* data, size_t size, char out[65]) {
    uint64_t sum = 14695981039346656037u;

    for (size_t i = 0; i < size; i++) {
        sum = (sum ^ ((const uint8_t*)data)[i]) * 1099511628211u;
    }

    for (int i = 0; i < 4; i++) {
        snprintf(out + 16 * i, 17, "%016llx", (unsigned long long)(sum + (unsigned)i));
    }

    return 1;
}

/* The player's text files, one at a time. */
static char data_file[32768];
static int data_file_broken;

int openrac_data_file_read(const char* name, char* out, size_t size) {
    assert(!strcmp(name, "rac3-servers.txt") && strlen(data_file) < size);
    snprintf(out, size, "%s", data_file);
    return (int)strlen(data_file);
}

int openrac_data_file_write(const char* name, const char* text) {
    assert(!strcmp(name, "rac3-servers.txt") && strlen(text) < sizeof data_file);

    if (!data_file_broken) {
        snprintf(data_file, sizeof data_file, "%s", text);
    }

    return !data_file_broken;
}

/* The game's own waits are not in this test. */
static int wait_held;

void rac3_mp_ui_hold_wait(int held) {
    wait_held = held;
}

static openrac_transport* expected_link;
static int no_hub;
/* The server that answers status questions, on a thread of theirs: its end of a socket, or -1. */
static atomic_int status_socket = -1;
/* The one host it answers for: a question of an earlier test may still be on its way. */
static const char* _Atomic status_host = "a";
/* How long a status question waits for its connection (mp_status.c). */
#define STATUS_CONNECT_MS 1500

openrac_transport* openrac_transport_connect(
    const char* host, const char* port, int wait, const char* plain, openrac_ticket** ticket
) {
    (void)port;

    if (wait == 1000 || (no_hub && !strcmp(host, HUB_DEFAULT_HOST))) {
        return NULL;
    }

    if (wait == STATUS_CONNECT_MS) {
        static openrac_transport status;

        if (strcmp(host, atomic_load(&status_host)) != 0) {
            return NULL;
        }

        status = (openrac_transport){.socket = atomic_exchange(&status_socket, -1), .blocked = 2};
        return status.socket < 0 ? NULL : &status;
    }

    (void)plain;
    (void)ticket;
    assert(expected_link);

    return expected_link;
}

static uint8_t memory[0x600000];
uint8_t* openrac_guest_base = memory;
gaddr openrac_guest_sp;
struct openrac_online_session openrac_online;
int openrac_game_language = 1;

static int test_voice, test_quick, quiet_mask;

/* Stand in for the shared settings store across account changes. */
enum {
    SAVED_OPTIONS = 96
};

static char saved_keys[SAVED_OPTIONS][40];
static int saved_options[SAVED_OPTIONS];

/* The per-player mute mask shares the same setter as the filter choices. */
void openrac_game_set_option(const char* key, int value) {
    if (!strcmp(key, "game_quiet_8")) {
        quiet_mask = value;
        return;
    }

    for (int i = 0; i < SAVED_OPTIONS; ++i) {
        if (!*saved_keys[i] || !strcmp(saved_keys[i], key)) {
            snprintf(saved_keys[i], sizeof saved_keys[i], "%s", key);
            saved_options[i] = value;
            return;
        }
    }

    assert(0);
}

int openrac_game_option(const char* key, int fallback) {
    for (int i = 0; i < SAVED_OPTIONS; ++i) {
        if (!strcmp(saved_keys[i], key)) {
            return saved_options[i];
        }
    }

    if (!strcmp(key, "game_quiet_8")) {
        return quiet_mask;
    }

    if (!strcmp(key, "game_quick_only")) {
        return test_quick;
    }

    return !strcmp(key, "game_voice") ? test_voice : fallback;
}

static int overlay = 39, width = 8;
static int events[512], event_count, unit_created;

gaddr openrac_guest_static(uint32_t size) {
    static gaddr next = 0x300000;
    gaddr result = next;

    next += (size + 15u) & ~15u;
    assert(next < sizeof memory);

    return result;
}

gaddr openrac_relocate_level_data(int from, gaddr address) {
    (void)from;
    return address;
}

gaddr rac3_mp_wide_player(int slot) {
    if (test_voice) {
        return slot == 23 ? 0x500000 : 0;
    }

    const gaddr base = mp_net_map_players();

    return base && slot >= 0 && slot < 8 ? GREF(gaddr, base + 4u * (unsigned)slot) : 0;
}

gaddr rac3_mp_wide_hero(int slot) {
    return rac3_mp_wide_player(slot);
}

int openrac_game_loaded_overlay(void) {
    return overlay;
}

/* The map's GUI panels are not in this test; nothing is put up. */
void mp_panel_tick(void) {}

uint32_t rac3_mp_wide_address(uint32_t addr, int table) {
    (void)table;
    return addr;
}

int rac3_mp_wide_available(void) {
    return 1;
}

int rac3_mp_wide_limit(void) {
    return 16;
}

void rac3_mp_ui_reset(void) {}

/* No match settings object: quick chat always uses the lobby set. */
gaddr rac3_mp_ui_settings(void) {
    return 0;
}

void rac3_mp_ui_channel_password(void) {}

/* No launcher: the social bridge answers nothing and no invitation names a room. */
int mp_social_request(const lobby_reply* r, const uint8_t* req, size_t size) {
    (void)r;
    (void)req;
    (void)size;
    return 0;
}

/* The launcher's answer to the game's social pipe (NULL: no launcher), and the last request. */
static const char* social_answer;
static char social_command[512];

int openrac_player_social(const char* command, char* answer, size_t capacity) {
    snprintf(social_command, sizeof social_command, "%s", command);

    if (!social_answer) {
        return 0;
    }

    snprintf(answer, capacity, "%s", social_answer);

    return 1;
}

int rac3_mp_wide_slots(void) {
    return width;
}

static int wide_kept, wide_held;

void rac3_mp_wide_set_slots(int slot_count) {
    width = slot_count < 8 ? 8 : slot_count;
    wide_held = 0;
}

void rac3_mp_wide_reset(void) {
    wide_held = 0;
}

void rac3_mp_wide_keep_settings(void) {
    wide_kept++;
}

void rac3_mp_wide_play_offline(void) {
    wide_held = width > 8;
}

int rac3_mp_wide_offline(void) {
    return wide_held;
}

uint32_t rac3_mp_wide_object_size(void) {
    return 512;
}

void rac3_mp_wide_object_clear(gaddr addr) {
    memset(G(addr), 0, 512);
}

void rac3_mp_wide_object(gaddr addr) {
    (void)addr;
}

/* The tests that need the match's state put it in place. */
static gaddr match_state;

gaddr rac3_mp_wide_mode(void) {
    return match_state;
}

gaddr rac3_mp_wide_settings(uint32_t offset, int slot) {
    assert(slot >= 0 && slot < width);
    int stride = !offset ? 16 : offset == 0x80 ? 8 : offset < 0x110 ? 2 : 4;

    if (slot >= 8) {
        return 0x57000 + 4 * offset + (slot - 8) * stride;
    }

    return GREF(gaddr, SETTINGS) + offset + slot * stride;
}

int rac3_mp_wide_mode_copy(uint32_t offset, int first, int count, uint8_t* bytes, int out) {
    (void)offset;
    (void)first;
    (void)count;
    (void)bytes;
    (void)out;

    return 0;
}

int rac3_mp_wide_end_pack(uint8_t* data, int length) {
    (void)data;
    (void)length;
    return 0;
}

void rac3_mp_wide_end_unpack(const uint8_t* data, int length) {
    assert(length == 9 && data[0] == 42);
    events[event_count++] = 102;
}

const char* openrac_build_commit(void) {
    return "12345678";
}

static int signer, conflicts, asked;

const char* openrac_env_string(const char* name) {
    return signer && !strcmp(name, "OPENRAC_SIGNER") ? "pipe" : NULL;
}

enum openrac_login_result openrac_player_answer(
    int is_hub, const char* challenge, size_t length, char* answer, size_t capacity
) {
    assert(length == 1 && *challenge == (is_hub ? 'h' : 's'));
    asked++;
    snprintf(answer, capacity, "%s", signer ? "proof" : "install");
    return signer ? OPENRAC_LOGIN_PLAYER : OPENRAC_LOGIN_GUEST;
}

int openrac_player_result(const uint8_t* data, size_t size) {
    (void)data;
    (void)size;
    return 1;
}

int openrac_player_career(uint8_t* bytes, int write) {
    (void)bytes;
    (void)write;
    return 0;
}

void openrac_player_conflict(void) {
    conflicts++;
}

int rac3_mp_ui_max_players(int fallback) {
    return fallback;
}

void rac3_mp_log(const char* format, ...) {
    (void)format;
}

static int dialog;
static char notice[257];
static int mod_count;
static int fix_flags = 3;

int rac3_mp_fix_flags(void) {
    return fix_flags;
}

struct openrac_online_mod openrac_game_online_mod(unsigned index) {
    if (index >= (unsigned)mod_count) {
        return (struct openrac_online_mod){0};
    }

    return index ? (struct openrac_online_mod){"data", "Map pack"}
                 : (struct openrac_online_mod){"input", "Extra pad"};
}

void rac3_mp_ui_join_error(int message) {
    dialog = message;
}

void rac3_mp_ui_action_result(int accepted) {
    dialog = accepted ? 0x1720 : 1;
}

void rac3_mp_ui_game_notice(int message) {
    dialog = message;
}

static int notice_kind = -1;
static char notice_action[32];

void rac3_mp_ui_notice(const char* text) {
    snprintf(notice, sizeof notice, "%s", text);
    notice_kind = -1;
    notice_action[0] = 0;
}

void rac3_mp_ui_server_notice(const char* text, int kind, const char* action) {
    snprintf(notice, sizeof notice, "%s", text);
    notice_kind = kind;
    snprintf(notice_action, sizeof notice_action, "%s", action);
}

void rac3_mp_ui_game_notice_detail(int text, const char* detail) {
    assert(text > 0);
    snprintf(notice, sizeof notice, "%s", detail);
}

int rac3_mp_ui_describe(const char* json, size_t n) {
    (void)json;
    (void)n;
    return 1;
}

/* The server's lobby texts for news_records: the message of the day, then the announcements. */
static const char* news_texts[8];

int rac3_mp_ui_news(int i, char* out, size_t size) {
    if (i < 0 || i >= 8 || !news_texts[i]) {
        return 0;
    }

    snprintf(out, size, "%s", news_texts[i]);

    return 1;
}

static int latency(int client) {
    return 0x10000 + client * 408;
}

static int native_departure;

static void membership(int args) {
    assert(GREF(gaddr, args + 4) == dme.conn);
    const int client = GREF(int, args + 8);

    events[event_count++] = GREF(int, args) == 1 ? -client : client;
    /* net_client_event: a host that loses slot zero's player raises START there. */
    const gaddr settings = GREF(gaddr, SETTINGS);

    if (native_departure && GREF(int, args) == 1 && GREF(int16_t, settings + 0xE0) == client) {
        GREF(int16_t, settings + 0xE0) = -1;
        GREF(int16_t, settings + 0xF0) = 7;
    }
}

static void destroy(int creator, int id) {
    assert(creator == 1 && obj_find(id) >= 0);
    GREF(int, SETTINGS + 4)++;
    events[event_count++] = -id;
}

static void finished(void) {
    events[event_count++] = -99;
    GREF(int, SETTINGS + 4) = 0;
}

static void host_change(int args) {
    assert(GREF(int, args) == 1 && GREF(int, args + 4) == 0);
    events[event_count++] = 102;
}

static int medius_host(int host) {
    assert(host == 1);
    events[event_count++] = 101;
    return 0;
}

static void settings_destroy(int creator, int id) {
    (void)creator;
    assert(obj_find(id) >= 0);
    events[event_count++] = -100;
    GREF(gaddr, SETTINGS) = 0;
}

static int lookup(int uid) {
    assert(uid == 0x1200004D);
    return unit_created ? 0x21000 : 0;
}

static void dispatch(int transport, int conn, int client, int buf, int length) {
    assert(transport == 1 && (gaddr)conn == dme.conn && client == 1);
    assert(length >= 3 && GREF(uint8_t, buf) == 2);
    const int channel = GREF(uint8_t, buf + 1);

    events[event_count++] = channel;

    if (channel == CHANNEL_UNIT_MESSAGE && GREF(uint8_t, buf + 10) == 1) {
        /* func_L39_0066C370 prepends every update, even with an occupied inbox. */
        assert(unit_created);
        GREF(gaddr, 0x21038)++;
    }
}

static void attach(int player_address) {
    assert((gaddr)player_address == net_player(1));
    const gaddr hero = 0x64000;

    GREF(gaddr, mp_net_map_players() + 4) = hero;
    GREF(int, hero + 0x2544) = 1;
    GREF(gaddr, hero + 0x2558) = player_address;
    GREF(int16_t, player_address + 0x1A6) = 1;
    events[event_count++] = 100;
}

static int dispatches;

static int lobby_dispatch(int a, int b, int c, int buf, int length, int end) {
    assert(!(a || b || c || end));
    const uint8_t* reply = G(buf);

    assert(reply[0] == 1);

    if (dispatches < 16) {
        assert(length == 130 && reply[1] == 0x3c && !get32(reply + 2 + 0x3c));
        assert(!strcmp((const char*)reply + 2 + 0x40, "N0000R"));

        if (!dispatches) {
            uint8_t request[0x6c] = {0};

            mp_net_lobby_request(1, 0x98, request, sizeof request);
        }
    } else {
        assert(length == 94 && reply[1] == 0x99);
        assert(get32(reply + 2 + M_STATUS) == (dispatches == 17 ? M_SUCCESS : -0x3c7));
    }

    dispatches++;

    return length - 2;
}

openrac_host_fn openrac_guest_function(gaddr addr) {
    switch (addr) {
        case RAC3_MADDR(0x00152FB8u):
            return (openrac_host_fn)lobby_dispatch;
        case 1:
            return (openrac_host_fn)membership;
        case 2:
            return (openrac_host_fn)destroy;
        case 3:
            return (openrac_host_fn)settings_destroy;
        case 4:
            return (openrac_host_fn)host_change;
        case 0x19B8D8:
        case 0x19B798:
            return (openrac_host_fn)medius_host;
        case 0x1999B8:
        case 0x199878:
            return (openrac_host_fn)attach;
        case 0x199D28:
        case 0x199BE8:
            return (openrac_host_fn)finished;
        case 0x14F690:
            return (openrac_host_fn)latency;
        case 0x14CE48:
            return (openrac_host_fn)dispatch;
        case 0x66C1F0:
            return (openrac_host_fn)lookup;
        default:
            abort();
    }
}

/* The custom map store: what it was asked to get, and how far the test says it is. */
static rac3_map_offer wanted_map;
static int map_state;

void rac3_map_store_want(const rac3_map_offer* offer) {
    wanted_map = *offer;
}

void rac3_map_store_forget(void) {
    memset(&wanted_map, 0, sizeof wanted_map);
    map_state = 0;
}

int rac3_map_store_state(void) {
    return map_state;
}

int rac3_map_store_enter(int level) {
    return level == wanted_map.base && map_state == RAC3_MAP_READY;
}

int rac3_map_store_proof(uint8_t proof[RAC3_MAP_PROOF]) {
    (void)proof;
    return 0;
}

void rac3_map_store_gameplay(uint8_t* file, size_t size, size_t room_for) {
    (void)size;
    (void)room_for;
    file[0] = 1;
}

size_t rac3_map_store_ground(
    const uint8_t* header, const uint8_t* level, size_t size, uint8_t* ground, size_t room_for
) {
    (void)header;
    (void)level;
    (void)ground;
    assert(size == 0x100 && room_for == GUEST_PORT_WORLDS_SIZE);

    return 64;
}

static void setup(void) {
    assert(!dme.first && !obj_count);
    room = (struct net_room_state){.in = 1,
                                   .capacity = 8,
                                   .count = 2,
                                   .host = 10,
                                   .m = {{.id = 10, .index = 0}, {.id = 20, .index = 1}}};
    srv.session = 10;
    server_clock.known = 1;
    dme.connected = dme.joined = 1;
    dme.conn = openrac_guest_static(CONN_SIZE);
    dme.args = openrac_guest_static(32);
    dme.buf = openrac_guest_static(DME_PACKET_MAX);
    GREF(int, dme.conn + CONN_SLOT) = 1;
    dme.cb_client = 1;
    dme.cb_host = 4;
    dme.reported[1] = 20;
    event_count = 0;
}

static void queue_app(int id, int flags, int channel, int op) {
    uint8_t bytes[112] = {0, 0, 0, (uint8_t)id, RELAY_TYPED, (uint8_t)flags, 2, (uint8_t)channel};
    int len = 104;

    if (channel == 7) {
        const int uid = (id == 20 ? 0x12000000 : 0x02000000) + 77;

        len = op == 0 ? 52 : 24;

        if (!op) {
            put32(bytes + 56, -1);
        }

        put32(bytes + 8, len);
        put32(bytes + 12, id == 20);
        put32(bytes + 16, op);
        put32(bytes + 20, uid);
        put32(bytes + 28, op == 0 ? 0x109A : op == 2 ? uid : 0);
    } else if (channel == 9) {
        len = 32;
        bytes[30] = (uint8_t)op;
    } else {
        bytes[20] = 0x81;
    }

    assert(mp_net_enqueue(PACKET_RELAY, (reader){bytes, 8u + len}));
}

/* Independent BLAKE2b-128 vectors (Python hashlib). Map 40's blank fixture
 * exercises the manifest and ignores the vtable's two addresses per record. */
static void integrity_round(void) {
    const uint8_t common[16] =
        {0x86,
         0x5d,
         0x52,
         0x4b,
         0x8f,
         0x12,
         0xa7,
         0x04,
         0xb3,
         0x63,
         0x5b,
         0xc5,
         0x40,
         0x88,
         0x76,
         0x10};
#ifdef RAC3_PAL
    const uint8_t regional[16] =
        {0xf5,
         0xac,
         0x21,
         0x7e,
         0x96,
         0xdb,
         0xfb,
         0x83,
         0x2e,
         0xbe,
         0xb5,
         0x9c,
         0x08,
         0x7b,
         0x9d,
         0x68};
#else
    const uint8_t regional[16] =
        {0xab,
         0xa7,
         0x21,
         0x99,
         0xf9,
         0x36,
         0xf1,
         0x20,
         0xbe,
         0xf7,
         0x79,
         0x7b,
         0x0f,
         0x57,
         0x3c,
         0xb5};
#endif
    const uint8_t empty[16] =
        {0x3d,
         0xaf,
         0x97,
         0xbc,
         0xe7,
         0x88,
         0x8f,
         0xd5,
         0x97,
         0x73,
         0xc6,
         0x6b,
         0xf6,
         0x47,
         0x45,
         0x9c};
    const uint8_t full[16] =
        {0x73,
         0x19,
         0xa9,
         0x15,
         0x0d,
         0xf2,
         0xb1,
         0x4d,
         0xe3,
         0x30,
         0x0b,
         0xf9,
         0x77,
         0x4f,
         0xc6,
         0xb7};
    const gaddr gs_data = 0x220000;

    const struct map_tables* tab = &integrity_maps[0];
    uint8_t init[43] = {0, 1, 0, 0, 0, 0, 4, 0, 0, 0, 5};

    uint8_t hash[32], zeros[128] = {0};

    for (int i = 0; i < 32; i++) {
        init[11 + i] = (uint8_t)i;
    }

    mp_blake2b(hash, init + 11, zeros, 0);
    assert(!memcmp(hash, empty, 16));
    mp_blake2b(hash, init + 11, zeros, sizeof zeros);
    assert(!memcmp(hash, full, 16));
    integrity_hash(hash, init + 1, 40, gs_data);
    assert(!memcmp(hash, common, 16) && !memcmp(hash + 16, regional, 16));

    /* A console with two players runs map 40 as program 50: its answer is the same. */
    const gaddr split_damage = integrity_maps[50 - 40].damage[0];
    uint8_t split[32], own_damage[4];

    memcpy(own_damage, G(split_damage), sizeof own_damage);
    memcpy(G(split_damage), G(tab->damage[0]), sizeof own_damage);
    integrity_hash(split, init + 1, 50, gs_data);
    memcpy(G(split_damage), own_damage, sizeof own_damage);
    assert(!memcmp(split, hash, sizeof split));

    const gaddr omitted[] =
        {gs_data + 0x170, gs_data + 0x19E, tab->gadgets + 0x70, tab->classes + 4};

    for (unsigned i = 0; i < sizeof omitted / sizeof *omitted; ++i) {
        GREF(uint8_t, omitted[i]) = 7;
        integrity_hash(hash, init + 1, 40, gs_data);
        assert(!memcmp(hash, common, 16));
        GREF(uint8_t, omitted[i]) = 0;
    }

    const gaddr fields[] = {gs_data + 0x184, tab->gadgets + 0x28, tab->classes, tab->damage[0]};

    for (unsigned i = 0; i < sizeof fields / sizeof *fields; ++i) {
        GREF(uint8_t, fields[i]) = 7;
        integrity_hash(hash, init + 1, 40, gs_data);
        assert((memcmp(hash, common, 16) != 0) == (i < 3));
        assert((memcmp(hash + 16, regional, 16) != 0) == (i == 3));
        GREF(uint8_t, fields[i]) = 0;
    }

    fix_flags = 0;
    integrity_hash(hash, init + 1, 40, gs_data);
    assert(memcmp(hash, common, 16));
    fix_flags = 3;
    room.in = 1;
    reader request = {init, sizeof init};

    on_frame(PACKET_INTEGRITY, &request);
    assert(!mp_net_integrity_ready(gs_data) && room.integrity.pending);
    overlay = 40;
    assert(!mp_net_integrity_ready(gs_data) && !room.integrity.pending);
    assert(srv.out_len == 46 && srv.out[4] == 15 && srv.out[5] == 2);
    assert(!memcmp(srv.out + 14, common, 16));
    srv.out_len = 0;
    uint8_t ok[] = {3, 0, 0, 0, 4, 0, 0, 0, 6};

    request = (reader){ok, sizeof ok};
    on_frame(PACKET_INTEGRITY, &request);
    assert(!mp_net_integrity_ready(gs_data));
    ok[8] = 5;
    request = (reader){ok, sizeof ok};
    on_frame(PACKET_INTEGRITY, &request);
    assert(mp_net_integrity_ready(gs_data));
    room = (struct net_room_state){0};
    overlay = 39;
}

static void hello(openrac_transport* stream) {
    expected_link = stream;
    net_link* links[] = {&hub, &srv};

    for (int i = 0; i < 2; i++) {
        net_link* link = links[i];

        mod_count = 2;
        link->stream = NULL;
        assert(!mp_net_link_open(link, "local", "7177", "A") && !link->stream);
        assert(!strcmp(notice, "Please turn off these mods and try again: Extra pad, Map pack"));
        mod_count = 0;
        assert(mp_net_link_open(link, "local", "7177", "A"));
        reader r = {link->out, link->out_len};
        char text[64];
        const int length = mp_net_rd_i32(&r);

        assert((size_t)length == r.n && mp_net_rd_u8(&r) == PACKET_HELLO);
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, NET_VERSION));
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, "A"));
        assert(mp_net_rd_u8(&r) == (link == &srv ? 255 : 254));
        assert(mp_net_rd_u16(&r) == 1);
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, openrac_build_commit()));
#ifdef RAC3_NTSC
        assert(mp_net_rd_u8(&r) == 2);
#else
        assert(mp_net_rd_u8(&r) == 1);
#endif
        assert(mp_net_rd_u8(&r) == RAC3_ROOM_LIMIT);
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, "none") && ERROR_MODS == 17);
        assert(
            mp_net_rd_i32(&r)
            == (link == &srv ? 15 | EXT_RESULTS | EXT_FILTERS | EXT_FAIRPLAY | EXT_NOTICES
                                   | EXT_ROOMS | EXT_INVITES | EXT_ADMIN | EXT_SCORE_PING
                                   | EXT_MODERATOR | EXT_VOICE_MUTE | EXT_QUICK_MATCH
                                   | EXT_STATE_REPEAT | EXT_MAPS | EXT_LATE_JOIN | EXT_BOTS
                             : EXT_RESULTS | EXT_FILTERS)
        );
        /* The hub extension mask stays unchanged. */
        assert(
            (15 | EXT_RESULTS | EXT_FILTERS | EXT_FAIRPLAY | EXT_NOTICES | EXT_ROOMS | EXT_INVITES
             | EXT_ADMIN | EXT_SCORE_PING | EXT_MODERATOR | EXT_VOICE_MUTE | EXT_QUICK_MATCH
             | EXT_STATE_REPEAT)
            == 65535
        );
        assert((EXT_RESULTS | EXT_FILTERS) == 48);
        assert(!r.n);
        link->out_len = 0;
        link->state = 1;
    }

    openrac_transport refused = {.socket = -1};

    hub.stream = &refused;
    uint8_t data[] = {ERROR_MODS};
    reader refusal_packet = {data, sizeof data};

    on_hub_frame(PACKET_ERROR, &refusal_packet);
    assert(!hub.stream && !strcmp(notice, "Please turn off mods and try again."));
    expected_link = NULL;
}

/* Exercise the split dispatchers and the Medius login, including requests racing a city login. */
static void offer(net_link* link, int flags) {
    const uint8_t bytes[21] = {[12] = (uint8_t)flags};
    reader r = {bytes, sizeof bytes};

    link->state = 1;
    link->out_len = 0;

    if (link == &hub) {
        on_hub_frame(PACKET_UDP, &r);
    } else {
        on_frame(PACKET_UDP, &r);
    }
}

static void challenge(net_link* link) {
    assert(link->out_len == 6 && link->out[4] == PACKET_ACCOUNT && link->out[5] == ACCOUNT_BEGIN);
    link->out_len = 0;
    const uint8_t bytes[] = {ACCOUNT_CHALLENGE, 0, 1, link == &hub ? 'h' : 's'};
    reader r = {bytes, sizeof bytes};

    on_account(link, &r);
    r = (reader){link->out, link->out_len};
    const int32_t n = mp_net_rd_i32(&r);

    assert((size_t)n == r.n && mp_net_rd_u8(&r) == PACKET_ACCOUNT);
    assert(mp_net_rd_u8(&r) == (signer ? ACCOUNT_PROOF : ACCOUNT_GUEST));
    char text[32];

    if (!signer) {
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, "Nick"));
    }

    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, signer ? "proof" : "install") && !r.n);
    link->out_len = 0;
}

static void accepted(net_link* link, int account, const char* name) {
    uint8_t bytes[30] = {ACCOUNT_LOGGED_IN};
    size_t n = strlen(name);

    assert(n <= 16);
    bytes[8] = (uint8_t)account;
    bytes[10] = (uint8_t)n;
    memcpy(bytes + 11, name, n);
    bytes[11 + n] = bytes[12 + n] = 0xFF;
    reader r = {bytes, 14 + n};

    if (link == &hub) {
        on_hub_frame(PACKET_ACCOUNT, &r);
    } else {
        on_frame(PACKET_ACCOUNT, &r);
    }
}

/* Drive the real game handlers on each new city connection, including the session
 * change. A rejected policy must close the link before ACCOUNT or CARD can go out. */
static void city_offer(uint8_t session, const uint8_t* bytes, size_t length) {
    const uint8_t hello[] = {0, 0, 0, session};
    reader greeting = {hello, sizeof hello};

    assert(srv.stream && srv.out_len > 4 && srv.out[4] == PACKET_HELLO);
    srv.out_len = 0;
    on_frame(PACKET_HELLO, &greeting);
    reader r = {bytes, length};

    on_frame(PACKET_UDP, &r);
}

#define RULES "Be kind. No cheats."
#define PRIVACY "We keep nothing."

/* Writes the end of an offer: the resume token and the digest of `text` and PRIVACY. Returns the
 * offer's size. */
static size_t rules_offer(uint8_t out[88], const char* text) {
    char whole[256], policy[65];
    const size_t rules_size = strlen(text) + 1;

    memcpy(whole, text, rules_size);
    memcpy(whole + rules_size, PRIVACY, sizeof PRIVACY);
    openrac_transport_hash(whole, rules_size + sizeof PRIVACY - 1, policy);
    memset(out, 0, 88);
    out[12] = FEATURE_KEYS;
    out[22] = 64;
    memcpy(out + 23, policy, 64);
    out[87] = 1;

    return 88;
}

static size_t add_text(uint8_t* out, const char* text) {
    const size_t n = strlen(text);

    out[0] = (uint8_t)(n >> 8);
    out[1] = (uint8_t)n;
    memcpy(out + 2, text, n);

    return n + 2;
}

/* Lets the next status question be answered by a server with the rules `text`, or with `size` bytes
 * of the answer alone. Returns the test's end of the socket. */
static int answer_rules(const char* text, size_t size) {
    uint8_t frame[4096] = {0};
    size_t n = 4;
    int pair[2];

    frame[n++] = PACKET_STATUS;
    frame[n++] = 1;
    frame[n++] = 2; /* a password */
    n += 4;         /* the players */
    n += add_text(frame + n, "LOCAL");
    n += add_text(frame + n, "LOCAL");
    n += add_text(frame + n, text);
    n += add_text(frame + n, PRIVACY);
    frame[n++] = 0;
    n = size && size < n ? size : n;
    frame[2] = (uint8_t)((n - 4) >> 8);
    frame[3] = (uint8_t)(n - 4);
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    assert(send(pair[1], frame, n, 0) == (ssize_t)n);
    atomic_store(&status_socket, pair[0]);

    return pair[1];
}

/* Runs the game until the question on show is answered. */
static const mp_rules_view* read_rules(int end) {
    for (int i = 0; i < 5000 && mp_rules()->loading; i++) {
        rules_pump();
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }

    assert(!mp_rules()->loading);

    if (end >= 0) {
        close(end);
    }

    return mp_rules();
}

static void forget_servers(void) {
    int count;

    for (const mp_known_server* row = mp_known(&count); count; row = mp_known(&count)) {
        mp_known_remove(row->host, row->port);
    }
}

/* What makes an address, and the player's own list. */
static void addresses(void) {
    char host[255], parsed[255], port[16], text[300];

    memset(host, 'a', 253);
    host[63] = host[127] = host[191] = '.';
    host[253] = 0;
    assert(mp_net_split_address(host, parsed, sizeof parsed, port, sizeof port));
    assert(!strcmp(host, parsed));
    snprintf(text, sizeof text, "%s.x", host);
    assert(!mp_net_split_address(text, parsed, sizeof parsed, port, sizeof port));

    static const char* const BAD[] = {
        "",
        "   ",
        ":7770",
        "a:0",
        "a:65536",
        "a:-1",
        "a:x",
        "a b",
        "a/b",
        "http://a",
        "a\tb",
        "a\n",
        "[::1",
        "[]:7770",
        "\xC5\x82.pl",
        "a@b",
        "%s%n",
    };

    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        assert(mp_servers_add(BAD[i]) == SERVER_BAD_ADDRESS && mp_servers_find(BAD[i]) == -1);
    }

    assert(mp_servers_add(text) == SERVER_BAD_ADDRESS);

    /* One server however it is written, with the usual port when none is given. */
    const int first = mp_servers_add("  Play.Example.ORG ");

    assert(first >= 0 && mp_servers_add("play.example.org:7770") == first);
    assert(mp_servers_find("PLAY.example.org") == first && lobby.regions_count == 1);
    assert(mp_servers_add("play.example.org:7771") != first);
    const int six = mp_servers_add("[::1]:7772");

    assert(six == 2 && mp_servers_find("[::1]:7772") == six);
    int count;
    const mp_server_row* rows = mp_servers(&count);

    assert(count == 3 && rows[0].added && !strcmp(rows[0].name, "play.example.org:7770"));
    assert(!strcmp(rows[2].name, "[::1]:7772") && !strcmp(rows[2].host, "::1"));
    mp_servers_remove(1);
    mp_servers_remove(9);
    mp_servers_remove(-1);
    assert(lobby.regions_count == 2 && mp_servers_find("[::1]:7772") == 1);

    /* The list has its limit, and room again after one is gone. */
    for (int i = 2; i < KNOWN_ADDED_MOST; i++) {
        snprintf(text, sizeof text, "host%d.example", i);
        assert(mp_servers_add(text) == i);
    }

    assert(mp_servers_add("one.more.example") == SERVER_LIST_FULL);
    mp_servers_remove(3);
    assert(mp_servers_add("one.more.example") == KNOWN_ADDED_MOST - 1);
    forget_servers();
    mp_servers_close();
    memset(&lobby, 0, sizeof lobby);
}

/* Exercise a complete launcher login without any hub, then select the top filter bit. */
static void discovery(void) {
    char key[65], policy[65], host[64];
    uint8_t bytes[88];
    const size_t size = rules_offer(bytes, RULES);

    memset(&lobby, 0, sizeof lobby);
    memcpy(policy, bytes + 23, 64);
    policy[64] = 0;

    /* More servers than the game has cities: the newest are listed. */
    for (int i = 0; i < NET_CITIES + 5; ++i) {
        snprintf(key, sizeof key, "%064x", i + 1);
        snprintf(host, sizeof host, "game%d.example", i);
        mp_known_accept(host, 7770 + i, key, policy, "Game");
    }

    openrac_transport stream = {.socket = -1};

    expected_link = &stream;
    no_hub = signer = 1;
    uint8_t request[0x66] = {7};

    memcpy(request + 0x26, "Nick", 5);
    mp_net_lobby_request(1, 7, request, sizeof request);
    assert(lobby.login_waiting && !hub.stream && srv.stream == &stream && net_login.hubless);
    assert(lobby.regions_count == NET_CITIES && net_login.region == 31);
    assert(!strcmp("game36.example", lobby.regions[31].host));
    snprintf(peer_key, sizeof peer_key, "%064x", 37);
    city_offer(105, bytes, size);
    assert(srv.chat && srv.login == LOGIN_CHALLENGE && !openrac_online.active);
    /* Mask 15 requests pings too. Only the low three bits come back on TCP 20.
     * The same offer cannot enable movement before login or on another city. */
    const uint8_t keys[81] = {1, [4] = 7, [8] = 105};
    reader secure = {keys, sizeof keys};

    on_frame(PACKET_SECURE_UDP, &secure);
    assert(!srv.state_relay);
    challenge(&srv);
    accepted(&srv, 0, "Key #1234");
    assert(srv.login == LOGIN_READY && !lobby.login_waiting && mp_net_login_id() == 105);
    assert(openrac_online.extended && srv.out_len > 4 && srv.out[4] == PACKET_CARD);
    on_frame(PACKET_SECURE_UDP, &secure);
    assert(srv.state_relay);
    lobby_queued = 0;
    mp_net_lobby_request(1, 0x8C, request, sizeof request);
    assert(lobby_queued == 32);

    for (int i = 0; i < 32; i++) {
        assert(get32(lobby_queue[i].bytes + 2 + 0x60) == (i == 31));
    }

    assert(select_city(40 + mp_net_city_slot(16)) && net_login.picked == 16);
    assert(!openrac_online.active && !srv.chat && !srv.state_relay);
    /* The same policy without the chat byte must still admit a discovery-only city. */
    snprintf(peer_key, sizeof peer_key, "%064x", 22);
    city_offer(106, bytes, size - 1);
    challenge(&srv);
    accepted(&srv, 0, "Key #1234");
    assert(srv.login == LOGIN_READY && !srv.chat && !srv.out_len);
    assert(openrac_online.active && !openrac_online.extended && openrac_online.session == 106);
    on_frame(PACKET_SECURE_UDP, &secure);
    assert(!srv.state_relay);
    const uint8_t movement_only[81] = {1, [4] = 5, [8] = 106};
    reader state = {movement_only, sizeof movement_only};

    on_frame(PACKET_SECURE_UDP, &state);
    assert(srv.state_relay && !openrac_online.extended);
    const int slot = mp_net_city_slot(3);

    put32(request + M_BODY, (int32_t)(1u << slot));
    put32(request + 0x28, 1);
    mp_net_lobby_request(4, 0x12, request, sizeof request);
    assert(net_login.picked == 3 && net_login.region == 3 && mp_net_login_id() == 105);
    char channel[32], expected[32];
    lobby_channel_name(channel, sizeof channel);
    snprintf(expected, sizeof expected, "CY%08X 00", (unsigned)slot);
    assert(!strcmp(channel, expected));

    /* Rules that are not accepted cannot trigger a proof: the player is asked. */
    size_t other = rules_offer(bytes, "Other rules.");

    snprintf(peer_key, sizeof peer_key, "%064x", 9);
    city_offer(107, bytes, other);
    assert(
        !srv.stream && mp_rules_waiting() && mp_rules()->changed
        && !strcmp(mp_rules()->key, peer_key)
    );
    assert(!srv.chat && !openrac_online.active && !srv.out_len && asked == 2);
    /* Nor can an offer that is not one. */
    assert(select_city(40 + mp_net_city_slot(5)) && !mp_rules_waiting());
    bytes[22] = 63;
    city_offer(109, bytes, other);
    assert(!srv.stream && srv.refusal_text && !mp_rules_waiting() && !srv.chat && asked == 2);
    hub_logout();
    expected_link = NULL;
    no_hub = signer = asked = lobby_queued = 0;
    forget_servers();

    /* WATCH has no end marker. Hold EndOfList until both additions have arrived. */
    lobby.watching = lobby.locations_waiting = 1;
    lobby.locations_ms = mp_net_host_ms();
    uint8_t added[] = {SERVERS_ADDED, 0, 0, 0,  1,  0, 2, 'E', 'U', 0, 1, 'A', 0, 1,
                       'a',           0, 0, 30, 90, 0, 0, 0,   1};
    reader r = {added, sizeof added};

    on_servers(&r);
    assert(lobby.locations_waiting && !lobby_queued);
    added[4] = 2;
    r = (reader){added, sizeof added};
    on_servers(&r);
    lobby.watched_ms -= CITIES_QUIET_MS;
    mp_net_lobby_give_up(0);
    assert(!lobby.locations_waiting && lobby_queued == 2);
    lobby_queued = 0;
    hub_logout();

    /* Stable IDs survive removal and insertion in the hub's view. */
    lobby.regions_count = 2;
    lobby.regions[0].id = 22;
    lobby.regions[1].id = 44;
    mp_net_city_snapshot();
    lobby.regions[0].id = 44;
    lobby.regions[1].id = 99;
    mp_net_city_snapshot();
    assert(mp_net_city_slot(0) == 1 && mp_net_city_slot(1) == 0);
    hub_logout();
}

/* Logs in at the hub and lists one server there. */
static void list_server(openrac_transport* stream) {
    uint8_t request[0x66] = {7};

    memcpy(request + 0x26, "Nick", 5);
    expected_link = stream;
    signer = 1;
    mp_net_lobby_request(1, 7, request, sizeof request);
    hub.session = 19;
    offer(&hub, FEATURE_SERVERS | FEATURE_KEYS);
    challenge(&hub);
    accepted(&hub, 0, "Nick");
    lobby.watched_ms = mp_net_host_ms();
    uint8_t added[] = {SERVERS_ADDED, 0, 0, 0,  1,  0, 2, 'E', 'U', 0, 1, 'A', 0, 1,
                       'a',           0, 0, 30, 90, 0, 0, 0,   1};
    reader r = {added, sizeof added};

    on_servers(&r);
}

/* The way into a server: its rules are read, then accepted, declined, changed or not there. */
static void rules_flow(void) {
    openrac_transport stream = {.socket = -1};
    uint8_t bytes[88];

    list_server(&stream);
    memset(peer_key, 'c', 64);
    assert(mp_net_city_enter(0) && srv.stream);
    size_t size = rules_offer(bytes, RULES);
    int end = answer_rules(RULES, 0);

    city_offer(50, bytes, size);
    assert(!srv.stream && mp_rules_waiting() && !mp_rules()->changed && !mp_rules()->review);

    /* The game's waits stand still, however long the player reads. */
    lobby.channel_waiting = 1;
    lobby.channel_ms = mp_net_host_ms() - 600000;
    mp_net_pump();
    assert(lobby.channel_waiting && wait_held && !srv.stream);

    /* A press before the rules are there, or for another question, accepts nothing. */
    const uint32_t id = mp_rules()->id;

    if (mp_rules()->loading) {
        mp_rules_answer(id, 1);
    }

    mp_rules_answer(id + 1, 1);
    mp_rules_answer(0, 1);
    const mp_rules_view* view = read_rules(end);

    assert(mp_rules_waiting() && !view->failed && view->locked && !strcmp(view->rules, RULES));
    assert(!strcmp(view->privacy, PRIVACY) && !strcmp(view->key, peer_key));

    /* A review does not take the place of the question. */
    mp_rules_review("a", 7770);
    assert(mp_rules()->id == id);

    /* No: nothing waits any more, nothing is saved, and the server is not asked by itself. */
    mp_rules_answer(id, 0);
    rules_pump();
    assert(!mp_rules_waiting() && !wait_held && !lobby.channel_waiting && !data_file[2]);
    net_login.tried_ms = 0;
    mp_net_srv_ensure();
    assert(!srv.stream && mp_rules_refused());

    /* The player goes there again and says yes: connected at once, and never asked again. */
    end = answer_rules(RULES, 0);
    assert(mp_net_city_enter(0) && srv.stream);
    city_offer(51, bytes, size);
    view = read_rules(end);
    assert(view->id != id && !view->failed);
    mp_rules_answer(view->id, 1);
    rules_pump();
    assert(
        !mp_rules_waiting() && srv.stream && strstr(data_file, "\nplay.test\t7770\t0\tccc") == NULL
    );
    assert(strstr(data_file, "\na\t7770\t0\tccc"));
    city_offer(52, bytes, size);
    challenge(&srv);
    accepted(&srv, 0, "Nick");
    assert(srv.login == LOGIN_READY);

    /* The server changed its rules between its offer and the answer: the text shown is what
     * counts, so the next offer asks again. */
    mp_net_srv_close();
    net_login.tried_ms = 0;
    mp_net_srv_ensure();
    size = rules_offer(bytes, "Newer rules.");
    end = answer_rules("Newest rules.", 0);
    city_offer(53, bytes, size);
    view = read_rules(end);
    assert(view->changed && !strcmp(view->rules, "Newest rules."));
    mp_rules_answer(view->id, 1);
    rules_pump();
    assert(srv.stream);
    end = answer_rules("Newer rules.", 0);
    city_offer(54, bytes, size);
    view = read_rules(end);
    assert(mp_rules_waiting() && !strcmp(view->rules, "Newer rules."));

    /* A disk that cannot be written still lets the player in until the game ends. */
    data_file_broken = 1;
    mp_rules_answer(view->id, 1);
    rules_pump();
    city_offer(55, bytes, size);
    assert(srv.login == LOGIN_CHALLENGE && !mp_rules_waiting());
    data_file_broken = 0;
    mp_net_srv_close();

    /* The key changed: the same rules, but nobody agreed to them with this server. */
    net_login.tried_ms = 0;
    mp_net_srv_ensure();
    memset(peer_key, 'd', 64);
    end = answer_rules("Newer rules.", 0);
    city_offer(56, bytes, size);
    assert(mp_rules_waiting() && mp_rules()->changed);
    read_rules(end);

    /* The player goes elsewhere while the question is open. */
    mp_net_remove_city(0);
    assert(!mp_rules_waiting());
    hub_logout();
    signer = asked = lobby_queued = 0;
    forget_servers();
}

/* Every answer that cannot be shown is a failure the player can try again, never a consent. */
static void rules_that_fail(void) {
    openrac_transport stream = {.socket = -1};
    uint8_t bytes[88];
    char large[1100];

    memset(large, 'x', sizeof large - 1);
    large[sizeof large - 1] = 0;
    list_server(&stream);
    memset(peer_key, 'c', 64);

    static const char* const BAD[] = {"", "   ", "a\nb", "\x1b[2J", "\xC3", "\x7f"};
    const size_t size = rules_offer(bytes, RULES);

    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0] + 2; i++) {
        const char* text = i < sizeof BAD / sizeof BAD[0] ? BAD[i] : i & 1 ? large : NULL;

        assert(mp_net_city_enter(0));

        if (!srv.stream) {
            net_login.tried_ms = 0;
            mp_net_srv_ensure();
        }

        const int end = text ? answer_rules(text, 0) : -1;

        city_offer((uint8_t)(60 + i), bytes, size);
        const mp_rules_view* view = read_rules(end);

        assert(view->failed && mp_rules_waiting());
        const uint32_t id = view->id;

        /* Again: the login itself is tried, and so is the question. */
        mp_rules_answer(id, 1);
        rules_pump();
        assert(srv.stream && !mp_rules_waiting() && !strstr(data_file, "\na\t"));
        mp_net_srv_close();
    }

    /* A short answer, cut at every place. */
    for (size_t n = 5; n < 60; n += 3) {
        const int end = answer_rules(RULES, n);

        mp_rules_review("a", 7770);
        assert(!mp_rules_waiting() && read_rules(end)->failed);
        mp_rules_answer(mp_rules()->id, 0);
        rules_pump();
        assert(!mp_rules()->id);
    }

    /* Read again from the list: nothing is saved, and closing leaves all as it was. */
    const int end = answer_rules(RULES, 0);

    mp_rules_review("a", 7770);
    assert(!strcmp(read_rules(end)->rules, RULES) && mp_rules()->review);
    mp_rules_answer(mp_rules()->id, 1);
    rules_pump();
    assert(!mp_rules()->id && !strstr(data_file, "\na\t") && !mp_rules_refused());
    hub_logout();
    signer = asked = lobby_queued = 0;
    expected_link = NULL;
}

/* A server of the player's that the hub lists too is one row, and stays when the hub drops it. */
static void own_and_hub(void) {
    openrac_transport stream = {.socket = -1};
    int count;

    assert(mp_known_add("a", 7770) && mp_known_add("b", 7770));
    list_server(&stream);
    const mp_server_row* rows = mp_servers(&count);

    assert(count == 2 && lobby.regions[0].id == 1);
    /* It is the hub's while the hub lists it. */
    assert(rows[0].hub && !rows[0].added && !rows[1].hub && rows[1].added);
    assert(mp_net_hub_cities() == 1 && mp_net_first_city() == 0);
    const int slot = mp_net_city_slot(0);

    const uint8_t removed[] = {SERVERS_REMOVED, 0, 0, 0, 1};
    reader r = {removed, sizeof removed};

    on_servers(&r);
    assert(lobby.regions_count == 2 && mp_net_city_own(&lobby.regions[0]));
    assert(mp_net_city_slot(0) == slot && !mp_net_hub_cities());
    rows = mp_servers(&count);
    assert(count == 2 && !rows[0].hub && rows[0].added);

    /* A hub may not use the ids of the player's own. */
    const uint8_t forged[] = {SERVERS_REMOVED, 0x40, 0, 0, 1};

    r = (reader){forged, sizeof forged};
    on_servers(&r);
    assert(lobby.regions_count == 2);
    mp_servers_remove(0);
    assert(lobby.regions_count == 1 && !strcmp(lobby.regions[0].host, "b"));
    hub_logout();
    signer = asked = lobby_queued = 0;
    expected_link = NULL;
    forget_servers();
}

static void logins(void) {
    openrac_transport stream = {.socket = -1};

    expected_link = &stream;
    uint8_t request[0x66] = {7};

    memcpy(request + 0x26, "Nick", 5);
    memcpy(request + 0x46, "local only", 11);
    assert(ERROR_MATCH_STARTED == 14 && ERROR_INCOMPATIBLE == 15 && ERROR_ALREADY_PLAYING == 16);

    signer = 1;
    mp_net_lobby_request(1, 7, request, sizeof request);
    assert(lobby.login_waiting && hub.login == LOGIN_OFFER);
    hub.session = 19;
    offer(&hub, FEATURE_SERVERS | FEATURE_KEYS);
    challenge(&hub);
    assert(!lobby_queued && !lobby.watching);
    accepted(&hub, 42, "Ratchet");
    assert(mp_net_hub_logged_in() && lobby.watching && stats.count == 1 && lobby_queued == 1);
    assert(get32(lobby_queue[0].bytes + 2 + M_BODY) == 42 && !strcmp(lobby.name, "Ratchet"));
    assert(hub.out[4] == PACKET_SERVERS && hub.out[5] == SERVERS_WATCH);

    assert(mp_net_srv_open("Ratchet"));
    srv.session = 23;
    offer(&srv, FEATURE_KEYS);
    challenge(&srv);
    uint8_t create[sizeof lobby.create_req] = {0};

    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    assert(!srv.out_len && lobby.create_waiting);
    accepted(&srv, 0, "Key #1234");
    assert(srv.login == LOGIN_READY && srv.out[4] == PACKET_PARTY && srv.out[5] == PARTY_CREATE);
    assert(asked == 2 && mp_net_login_id() == 42 && !strcmp(lobby.name, "Ratchet"));

    /* A player copy has no client-written fields. Its exact signature acknowledges
     * receipt on the game link and the whole envelope goes to the hub unchanged. */
    srv.out_len = hub.out_len = 0;
    const uint8_t grant[] = {RESULTS_INDEX, 1};
    reader result_frame = {grant, sizeof grant};

    on_hub_frame(PACKET_RESULTS, &result_frame);
    assert(hub.verified_index && !srv.account && hub.account == 42);
    uint8_t copy[301] = {RESULTS_SIGNED_RESULT};

    memcpy(copy + 1, "OpenRAC/SIGNED_RESULT", sizeof "OpenRAC/SIGNED_RESULT");
    copy[1 + sizeof "OpenRAC/SIGNED_RESULT"] = 1;
    copy[300] = 0x42;
    result_frame = (reader){copy, sizeof copy};
    on_frame(PACKET_RESULTS, &result_frame);
    assert(!srv.out_len && !hub.out_len);
    srv.account = 42;
    result_frame = (reader){copy, sizeof copy};
    on_frame(PACKET_RESULTS, &result_frame);
    assert(srv.out_len == 71 && srv.out[4] == PACKET_RESULTS && srv.out[5] == RESULTS_ACK);
    assert(!memcmp(srv.out + 7, copy + sizeof copy - 64, 64));
    assert(hub.out_len == 5 + sizeof copy && hub.out[4] == PACKET_RESULTS);
    assert(!memcmp(hub.out + 5, copy, sizeof copy));
    hub.out_len = 0;
    lobby.create_waiting = 0;
    srv.out_len = 0;
    hub_logout();
    assert(!hub.stream && !srv.stream && !stats.count && !lobby.watching);

    signer = 0;
    mp_net_lobby_request(1, 7, request, sizeof request);
    hub.session = 21;
    offer(&hub, FEATURE_SERVERS | FEATURE_KEYS);
    challenge(&hub);
    accepted(&hub, 0, "Guest Nick");
    assert(lobby.watching && !stats.count && mp_net_login_id() == 21);
    const member self = {.id = srv.session};

    assert(mp_net_member_game_id(&self) == 21);
    hub_logout();

    /* A legacy service cannot trigger signing even if it sets the key bit. */
    stream.plain = 1;
    mp_net_lobby_request(1, 7, request, sizeof request);
    offer(&hub, FEATURE_SERVERS);
    assert(mp_net_hub_logged_in() && !stats.count);
    assert(mp_net_srv_open("Nick"));
    offer(&srv, FEATURE_KEYS);
    assert(srv.login == LOGIN_READY && !srv.out_len && asked == 3);
    assert(!srv.chat && !srv.state_relay && !openrac_online.extended);
    hub_logout();

    /* An accented profile name goes to the server in plain letters. */
    memcpy(request + 0x26, "J\x80\x11r\x80", 6);
    mp_net_lobby_request(1, 7, request, sizeof request);
    assert(!strcmp(net_login.requested, "Jer"));
    hub_logout();
    memcpy(request + 0x26, "Nick\0", 6);

    signer = 1;
    assert(mp_net_srv_open("Nick"));
    offer(&srv, FEATURE_KEYS);
    assert(!srv.stream && asked == 3);
    stream.plain = 0;
    net_login.direct = 1;
    mp_net_lobby_request(1, 7, request, sizeof request);
    offer(&srv, FEATURE_KEYS);
    challenge(&srv);
    assert(lobby.login_waiting);
    const uint8_t error[] = {16};
    reader r = {error, sizeof error};

    on_frame(PACKET_ERROR, &r);
    assert(conflicts == 1 && !srv.stream && !lobby.login_waiting);
    assert(get32(lobby_queue[lobby_queued - 1].bytes + 2 + M_STATUS) == M_LOGIN_FAILED);
    mp_net_lobby_request(1, 7, request, sizeof request);
    offer(&srv, FEATURE_KEYS);
    challenge(&srv);
    accepted(&srv, 42, "Ratchet");
    assert(srv.login == LOGIN_READY && !lobby.login_waiting && conflicts == 1);

    /* A direct server announces its verified ladder. The disc knows this player
     * by session, while the read goes out with the verified account id. */
    srv.session = 71;
    srv.out_len = 0;
    stats.ladder_known = 1;
    stats.budget = STATS_BURST;
    uint8_t query[0x1AC] = {0};

    put32(query + 0x18, 71);
    assert(!mp_net_stats_request_from_game(4, 0x0D, query, sizeof query));
    const uint8_t index[] = {RESULTS_INDEX, 1};

    r = (reader){index, sizeof index};
    on_frame(PACKET_RESULTS, &r);
    assert(srv.verified_index && mp_net_stats_request_from_game(4, 0x0D, query, sizeof query));
    assert(stats.count == 1 && srv.out[4] == PACKET_STATS && srv.out[5] == STATS_LADDER_READ);
    assert(srv.out[srv.out_len - 5] == 42);
    const uint8_t ranks[18] = {STATS_LADDER_READ, [8] = 42, [13] = 1, [17] = 100};

    r = (reader){ranks, sizeof ranks};
    on_frame(PACKET_STATS, &r);
    assert(!stats.count);
    const uint8_t* row = lobby_queue[lobby_queued - 1].bytes + 2;

    assert(get32(row + M_BODY) == 71 && get32(row + 0x20) == 100);

    /* A selected index answers here without writing to the current server. */
    selected_index = 1;
    social_answer = "00000000010000007b";
    assert(mp_net_stats_request_from_game(4, 0x0D, query, sizeof query));
    assert(!stats.count && !strcmp(social_command, "rank2 2 42 0 0 1 1"));
    assert(get32(lobby_queue[lobby_queued - 1].bytes + 2 + 0x20) == 123);
    selected_index = 0;
    social_answer = NULL;

    /* A page with no rows must still terminate the disc's wait. */
    assert(mp_net_stats_request_from_game(4, 0x0F, query, sizeof query));
    const uint8_t empty[6] = {STATS_LADDER_PAGE};

    r = (reader){empty, sizeof empty};
    on_frame(PACKET_STATS, &r);
    assert(!stats.count && get32(lobby_queue[lobby_queued - 1].bytes + 2 + 0x1D4) == 1);
    hub_logout();
    assert(!srv.verified_index);

    assert(mp_net_srv_open("Nick"));
    offer(&srv, FEATURE_KEYS);
    const uint8_t short_frame[] = {ACCOUNT_CHALLENGE, 0, 2, 's'};

    r = (reader){short_frame, sizeof short_frame};
    on_frame(PACKET_ACCOUNT, &r);
    assert(!srv.stream && asked == 5 && conflicts == 1);

    /* The city can refuse a proof while a JOIN is waiting for admission. */
    net_login.direct = 0;
    assert(mp_net_srv_open("Nick"));
    offer(&srv, FEATURE_KEYS);
    challenge(&srv);
    lobby.join_waiting = 1;
    r = (reader){error, sizeof error};
    on_frame(PACKET_ERROR, &r);
    assert(!srv.stream && conflicts == 2 && dialog == 0x28 && GREF(int, NET_BLOCK + 0x634) == 2);
    lobby.join_waiting = 0;

    /* Keep-alives during authentication cannot leave a link stuck forever. */
    assert(mp_net_srv_open("Nick"));
    offer(&srv, FEATURE_KEYS);
    srv.login_ms -= LOGIN_GIVE_UP_MS;
    assert(!link_pump(&srv, on_frame) && !srv.stream);
    signer = 0;
    net_login = (struct net_login_state){.region = -1, .picked = -1};
    lobby = (struct net_lobby_state){0};
    lobby_queued = 0;
    expected_link = NULL;
}

static void burst(void) {
    setup();
    GREF(gaddr, SETTINGS) = 0x50000;
    GREF(int16_t, 0x500E2) = 1;

    for (int i = 0; i < 96; i++) {
        queue_app(20, 0x50, 5, i);
    }

    /* 16 movement packets wait, the next drops the oldest. A reliable one starts again. */
    for (int i = 0; i < MOVEMENT_BACKLOG + 1; i++) {
        queue_app(20, 0x80, 9, i);
    }

    queue_app(20, 0xC0, 9, 9);
    queue_app(20, 0x80, 9, 10);
    assert(dme.queued == 98 + MOVEMENT_BACKLOG && dme.dropped_channel[9] == 1);
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    dme.heroes_ready = 1;
    dme_deliver();
    assert(event_count == 98 + MOVEMENT_BACKLOG && !dme.first && !dme.bytes);
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* A host drop or LEFT must retire both players while the objects are still
 * addressable, then release settings last when the entire room ends. */
static void lifetime(void) {
    setup();
    const unsigned generation = dme.generation;

    gs_wide.type = 0;
    obj_type[0].size = 0x1A4;
    obj_type[0].on_destroy = 3;
    obj_type[1].size = PLAYER_BYTES;
    obj_type[1].on_destroy = 2;
    assert(obj_new(42, 0, 0, 0, 4) == 0);
    GREF(gaddr, SETTINGS) = objs[0].data;
    assert(obj_new(43, 1, 1, 1, 2) == 1);
    assert(obj_new(44, 1, 1, 1, 2) == 2);
    assert(mp_func_0016ED68(43) == 8);
    queue_app(20, 0x50, 5, 0);
    uint8_t left[] = {PARTY_LEFT, 0, 0, 0, 20};

    assert(mp_net_enqueue(PACKET_PARTY, (reader){left, sizeof left}));
    dme_deliver();
    const int order[] = {5, -1, -44, -43, -99};

    assert(event_count == 5 && !memcmp(events, order, sizeof order));
    assert(obj_count == 1 && dme.reported[1] == 0 && !mp_net_room_member(20));
    assert(!mp_func_0016ED00(0x80, 42) && GREF(gaddr, 0x80) == objs[0].record);
    assert(!mp_func_0016ED00(0x80, 44) && !GREF(gaddr, 0x80));
    assert(mp_func_0016ED00(0, 44) == 23);
    /* The translated caller of func_0016EC18 supplies the name and type directly. */
    assert(mp_func_0016EC18(0x80, 1, 2, 0, 5, 6, 7, 0, 0, 1) == 23);
    assert(!mp_func_0016EC18(0x80, 1, 2, 0, 5, 6, 7, 0, 0x90, 1));
    const int id = GREF(int, 0x80);

    assert(!mp_func_0016ED68(id) && dme.player_object[0] == id);
    assert(GREF(uint8_t, objs[1].record + 1) == 5 && GREF(int, objs[1].record + 0x30) == 6);
    obj_type[1].on_destroy = 0;
    queue_app(20, 0x50, 7, 0);
    GREF(int, NET_BLOCK + 0x12C) = 1;
    GREF(int, NET_BLOCK + 0x130) = 2;
    GREF(int, NET_BLOCK + 0x148) = 3;
    GREF(uint8_t, NET_BLOCK + 0x6AD + 3) = 1;
    mp_net_party_gone();
    assert(!GREF(int, NET_BLOCK + 0x12C) && !GREF(int, NET_BLOCK + 0x130));
    assert(!GREF(int, NET_BLOCK + 0x148) && !GREF(uint8_t, NET_BLOCK + 0x6AD + 3));
    assert(GREF(int, NET_BLOCK + 8) == -1);
    assert(event_count == 6 && events[5] == -100);
    assert(!obj_count && obj_next == 1 && !dme.player_object[0] && !dme.first);
    assert(dme.error == 12 && !dme.connected && !dme.drops && dme.generation == generation + 1);
    assert(!GREF(gaddr, SETTINGS));
}

static void units(void) {
    setup();
    overlay = 40;
    dme.heroes_ready = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 7 * 4) = 0x66C110;
    GREF(int, unit_classes[0]) = 0;
    GREF(gaddr, mp_net_map_players() + 0x140) = 0x20000;
    GREF(gaddr, 0x20084) = 0x20100;
    queue_app(20, 0x50, 7, 0);
    queue_app(20, 0x50, 7, 1);
    queue_app(20, 0x50, 7, 1);
    dme_deliver();
    assert(!event_count && dme.queued == 3);
    GREF(int, unit_classes[0]) = 0x109A;
    GREF(gaddr, unit_classes[0] + 12) = 1;
    dme_deliver();
    assert(event_count == 1 && dme.queued == 2);
    unit_created = 1;
    dme_deliver();
    assert(event_count == 3 && !dme.queued && !dme.drops);
    assert(GREF(gaddr, 0x21038) == 2);
    GREF(gaddr, 0x21038) = 0;
    unit_created = 0;
    queue_app(20, 0x50, 7, 1);
    queue_app(20, 0x50, 7, 2);
    dme_deliver();
    assert(event_count == 4 && !dme.queued && dme.dropped_channel[7] == 1);
    /* Short bodies never reach unit_orphaned. A late update after a destroy
     * must not hold later traffic behind this UID. */
    uint8_t cut[] = {0, 0, 0, 20, RELAY_TYPED, 0x50, 2, 7, 24};

    assert(mp_net_enqueue(PACKET_RELAY, (reader){cut, sizeof cut}) && !dme.queued);
    queue_app(20, 0x50, 7, 1);
    queue_app(20, 0x50, 5, 0);
    dme_deliver();
    assert(event_count == 5 && events[4] == 5 && !dme.queued && dme.dropped_channel[7] == 3);
    overlay = 39;
    mp_net_party_gone();
}

/* Players keep moving while a unit message waits for its unit. Everything else keeps its place. */
static void players_pass_units(void) {
    setup();
    overlay = 40;
    dme.heroes_ready = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = GREF(int16_t, 0x500E8) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 7 * 4) = 0x66C110;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    GREF(int, unit_classes[0]) = 0;
    GREF(gaddr, unit_classes[0] + 12) = 0;
    GREF(gaddr, mp_net_map_players() + 0x140) = 0x20000;
    GREF(gaddr, 0x20084) = 0x20100;
    unit_created = 0;
    queue_app(20, 0x50, 7, 0);
    queue_app(20, 0x80, 9, 0);
    queue_app(20, 0x50, 5, 0);
    queue_app(20, 0x80, 9, 1);
    dme_deliver();
    assert(event_count == 2 && events[0] == 9 && events[1] == 9);
    assert(dme.queued == 2 && !dme.drops);

    /* The unit's class is here now: its message and the one behind it run in order. */
    GREF(int, unit_classes[0]) = 0x109A;
    GREF(gaddr, unit_classes[0] + 12) = 1;
    dme_deliver();
    assert(event_count == 4 && events[2] == 7 && events[3] == 5 && !dme.queued);
    GREF(gaddr, SETTINGS) = 0;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 0;
    GREF(gaddr, 0x21038) = 0;
    unit_created = 0;
    overlay = 39;
    mp_net_party_gone();
}

/* Only a touch tap in a typing field may request the system keyboard. */
static void test_match_keyboard(void) {
    struct openrac_chat_editor editor = {.open = 1};
    assert(openrac_chat_keyboard_tap(&editor, 1, 1, 0));
    assert(!openrac_chat_keyboard_tap(&editor, 0, 1, 0));
    assert(!openrac_chat_keyboard_tap(&editor, 1, 1, 1));
    assert(!openrac_chat_keyboard_tap(&editor, 1, 0, 0));
    editor.quick = 1;
    assert(!openrac_chat_keyboard_tap(&editor, 1, 1, 0));
    editor.quick = 0;
    editor.player = 10;
    assert(!openrac_chat_keyboard_tap(&editor, 1, 1, 0));
}

/* A long pause, an open menu and a map load cannot consume a new line's display time. */
static void test_chat_return(void) {
    setup();
    openrac_online.lines = 0;
    room.in = room.started = 1;
    openrac_online.match = 1;
    openrac_online.hud.visible = 0;
    history((chat_line){.text = "Paused"});
    const int64_t received = openrac_online.history[0].time;
    const int64_t back = received + 120000;

    assert(!mp_chat_present(back));
    history((chat_line){.text = "Menu"});
    openrac_online.hud.visible = 1;
    room.loading = 1;
    openrac_online.match = 0;
    history((chat_line){.text = "Loading"});
    openrac_online.match = 1;
    assert(!mp_chat_present(back));
    room.loading = 0;
    assert(mp_chat_present(back) && mp_chat_present(back + 100));
    assert(openrac_online.history[0].time == received);
    assert(openrac_online.lines == 3);

    for (int i = 0; i < openrac_online.lines; ++i) {
        assert(openrac_online.history[i].shown == back);
    }

    history((chat_line){.text = "Old room"});
    mp_net_party_gone();
    assert(openrac_online.history[3].shown == openrac_online.history[3].time);
    openrac_online.lines = openrac_online.match = openrac_online.hud.visible = 0;
}

static void admission(void) {
    setup();
    room.count = 1;
    dme.reported[1] = 0;
    queue_app(20, 0x50, 5, 0);
    uint8_t join[] = {PARTY_JOINED, 0, 0, 0, 20, 0, 1, 'B'};
    const uint8_t slots_bad[] = {PARTY_SLOTS, 2, 0, 0, 0, 20, 0, 0, 0, 0, 10, 0};
    const uint8_t slots_ok[] = {PARTY_SLOTS, 2, 0, 0, 0, 20, 1, 0, 0, 0, 10, 0, 8};

    assert(mp_net_enqueue(PACKET_PARTY, (reader){join, sizeof join}));
    assert(mp_net_enqueue(PACKET_PARTY, (reader){slots_bad, sizeof slots_bad}));
    dme_deliver();
    assert(!event_count && dme.queued == 1 && mp_net_room_index_of(20) == -1);
    assert(mp_net_enqueue(PACKET_PARTY, (reader){slots_ok, sizeof slots_ok}));
    dme_deliver();
    assert(event_count == 2 && events[0] == 1 && events[1] == 5);
    assert(room.controls && !dme.first && mp_net_room_index_of(20) == 1);
    const uint8_t away[] = {PARTY_RESUME, 0, 0, 0, 20, 0};

    assert(mp_net_enqueue(PACKET_PARTY, (reader){away, sizeof away}));
    dme_deliver();
    assert(event_count == 3 && events[2] == -1 && room.m[1].excluded);
    assert(mp_net_room_member(20)->away);
    int32_t id;
    int client;
    char name[32];

    assert(rac3_mp_net_client_of(20) == -1 && mp_net_room_index_of(20) == 1);
    assert(!rac3_mp_net_member(1, &id, &client, name, sizeof name));
    room.started = 1;
    const uint8_t back[] = {PARTY_RESUME, 0, 0, 0, 20, 1};

    assert(mp_net_enqueue(PACKET_PARTY, (reader){back, sizeof back}));
    dme_deliver();
    assert(event_count == 3 && room.m[1].excluded);
    assert(!mp_net_room_member(20)->away);
    mp_net_party_gone();
}

/* An old server can relay a packet before announcing the client that
 * reuses the next departure's slot. Allow the mapping to finish first. */
static void early_replacement(void) {
    setup();
    room.m[1].id = dme.reported[1] = 30;
    dme.heroes_ready = 1;
    const uint8_t left[] = {PARTY_LEFT, 0, 0, 0, 30};
    const uint8_t joined[] = {PARTY_JOINED, 0, 0, 0, 20, 0, 1, 'B', 1};
    const uint8_t slot_packet[] = {PARTY_SLOTS, 2, 0, 0, 0, 20, 1, 0, 0, 0, 10, 0};

    queue_app(30, 0x50, 5, 0);
    queue_app(20, 0x50, 5, 0);
    assert(mp_net_enqueue(PACKET_PARTY, (reader){left, sizeof left}));
    assert(mp_net_enqueue(PACKET_PARTY, (reader){joined, sizeof joined}));
    assert(mp_net_enqueue(PACKET_PARTY, (reader){slot_packet, sizeof slot_packet}));
    dme_deliver();
    const int expected[] = {5, -1, 1, 5};

    assert(event_count == 4 && !memcmp(events, expected, sizeof expected));
    assert(!dme.first && !dme.drops && dme.reported[1] == 20);
    mp_net_party_gone();
}

/* INFO may follow a relay from the host. Neither INFO nor a valid slot
 * assignment alone should make the world joinable. */
static void initial_roster(void) {
    const uint8_t info[] = {PARTY_INFO, 0,  4, 'C', 'O', 'D', 'E', 0, 0,  0, 10, 2,   0, 0,
                            0,          10, 0, 1,   'A', 0,   0,   0, 20, 0, 1,  'B', 0, 0};
    const uint8_t slot_packet[] = {PARTY_SLOTS, 2, 0, 0, 0, 20, 3, 0, 0, 0, 10, 0, 4};
    const uint8_t end[] = {PARTY_END};

    srv.session = 20;
    server_clock.known = 0;
    lobby_queued = 0;
    lobby.join_waiting = 1;
    lobby.join_capacity = 8;
    strcpy(lobby.join_code, "CODE");
    put32(lobby.join_req + 0x28, M_WORLD_LISTED);
    width = 16;
    assert(mp_net_enqueue(PACKET_PARTY, (reader){info, sizeof info}));
    assert(mp_net_enqueue(PACKET_PARTY, (reader){end, sizeof end}));
    mp_net_admit();
    assert(!lobby.join_waiting && !room.in && !pending.count && width == 8);
    assert(lobby_queued == 1 && get32(lobby_queue[0].bytes + 2 + M_STATUS) == M_GAME_NOT_FOUND);

    lobby.join_waiting = 1;
    queue_app(10, 0x50, 7, 0);
    assert(mp_net_enqueue(PACKET_PARTY, (reader){info, sizeof info}));
    mp_net_admit();
    assert(lobby.join_waiting && !room.in && dme.queued == 1);
    assert(mp_net_enqueue(PACKET_PARTY, (reader){slot_packet, sizeof slot_packet}));
    mp_net_admit();
    assert(lobby.join_waiting && !room.in);
    const uint8_t generation[] = {FAIR_GENERATION, 0, 0, 0, 17};

    on_frame(PACKET_INTEGRITY, &(reader){generation, sizeof generation});
    assert(dme.fair_generation == 17 && !dme.fair_activity);
    server_clock.known = 1;
    server_clock.offset = INT64_C(0x52000000) - mp_net_host_ms();
    mp_net_party_clock_ready();
    assert(!room.origin); /* Legacy positive high half of the clock. */
    assert(room.in && room.capacity == 4 && room.controls && !lobby.join_waiting);
    assert(mp_net_room_index_of(20) == 3 && room.world == M_WORLD_LISTED);
    assert(lobby_queued == 2 && get32(lobby_queue[1].bytes + 2 + M_STATUS) == M_SUCCESS);
    assert(dme.queued == 1 && dme.first->from == 10);
    /* A repeated INFO/SLOTS pair must preserve the negotiated generation. */
    assert(dme.fair_generation == 17 && !dme.fair_activity);
    const uint8_t next[] = {FAIR_GENERATION, 0, 0, 0, 18, 1};

    on_frame(PACKET_INTEGRITY, &(reader){next, sizeof next});
    on_frame(PACKET_PARTY, &(reader){info, sizeof info});
    on_frame(PACKET_PARTY, &(reader){slot_packet, sizeof slot_packet});
    assert(dme.fair_generation == 18 && dme.fair_activity);
    mp_net_party_leave();
    assert(!dme.fair_generation);
    assert(!room.in && !dme.first && !pulse.active);
    mp_net_heartbeat_start();
    assert(pulse.active && pulse.running);
    pulse_stop();
}

/* CREATE reads the spinner. JOIN and FIND use the selected split-screen
 * flag even if the previous guest session left a different count at +12. */
static void admission_fields(void) {
    const int requests[] = {PARTY_CREATE, PARTY_JOIN, PARTY_FIND};

    create_locals = 0x40000;
    lobby.own.max_players = 6;

    for (int players = 1; players <= 2; players++) {
        for (int i = 0; i < 3; i++) {
            const int op = requests[i];

            GREF(int32_t, NET_BLOCK + 12) = 3 - players;
            GREF(uint8_t, NET_BLOCK + 0xAA) = op == PARTY_CREATE ? players == 1 : players == 2;
            GREF(int32_t, create_locals + SPINNER_VALUE) =
                op == PARTY_CREATE ? players : 3 - players;
            srv.out_len = 0;
            mp_net_admission(op, "ROOM");
            reader r = {srv.out, srv.out_len};
            const int length = mp_net_rd_i32(&r);

            assert((size_t)length == r.n && mp_net_rd_u8(&r) == PACKET_PARTY);
            assert(mp_net_rd_u8(&r) == op);
            char text[32];

            if (op != PARTY_FIND) {
                mp_net_rd_text(&r, text, sizeof text);
                assert(!strcmp(text, "ROOM"));
            }

            mp_net_rd_text(&r, text, sizeof text);
            assert(!strcmp(text, NET_FAMILY) && mp_net_rd_u8(&r) == players);

            if (op == PARTY_CREATE) {
                assert(mp_net_rd_u8(&r) == 6);
            }

            assert(!r.n);
        }
    }

    GREF(uint8_t, NET_BLOCK + 0xAA) = 0;
    create_locals = 0;

    /* The online menus keep the choice themselves, and what was told stands when it changes. */
    test_front = 1;
    test_seats = 2;
    assert(mp_net_local_players() == 2 && mp_net_ask_players() == 2);
    test_seats = 1;
    assert(mp_net_local_players() == 1 && mp_net_admitted_players() == 2);
    mp_net_admission(PARTY_JOIN, "ROOM");
    assert(mp_net_admitted_players() == 1);
    test_front = 0;
    srv.out_len = 0;
}

/* The host gives both players of a console one team, wherever their slots are, and balances the
 * consoles between the teams. */
static void shared_team(void) {
    setup();
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(gs()), 0, 0x200);
    memset(G(gs() + GS_CLIENT), -1, 16);
    GREF(int16_t, at(GS_CLIENT, 0)) = 0;
    GREF(int16_t, at(GS_CLIENT, 1)) = 1;
    GREF(int16_t, at(GS_CLIENT, 3)) = 1;
    GREF(uint8_t, gs() + GS_TEAM_PLAY) = 1;
    rac3_room_frame();
    assert(rac3_room_player_at(0)->team == 0);
    assert(rac3_room_player_at(1)->team == 1 && rac3_room_player_at(3)->team == 1);
    assert(!rac3_room_slot_local(1) && rac3_room_slot_local(3) == 1 && !rac3_room_slot_local(2));
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* A guest can edit player two several times before the host echoes player one. */
static void pending_edits(void) {
    setup();
    room.host = 20;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(gs()), 0, 0x200);
    memset(G(gs() + GS_CLIENT), -1, 16);
    GREF(int16_t, at(GS_CLIENT, 0)) = 1;
    GREF(int16_t, at(GS_CLIENT, 1)) = 0;
    GREF(int16_t, at(GS_CLIENT, 3)) = 0;
    GREF(uint8_t, gs() + GS_TEAM_PLAY) = 1;
    rac3_room_frame();
    rac3_room_skin_local(0, 3);
    rac3_room_team_local(1, 1);
    rac3_room_skin_local(1, 8);
    /* One READY for both players of the split screen, and one more press takes both back. */
    assert(!rac3_room_ready_here() && rac3_room_toggle_ready() && rac3_room_ready_here());
    const rac3_room_player* other = rac3_room_player_at(3);

    assert(other && other->ready && other->team == 1 && other->skin == 8);
    assert(rac3_room_player_at(1)->skin == 3 && rac3_room_player_at(1)->ready);
    assert(rac3_room_toggle_ready() && !other->ready && !rac3_room_player_at(1)->ready);
    /* A new skin of one of them asks for READY again, which leaves the other's alone. */
    assert(rac3_room_toggle_ready());
    rac3_room_skin_local(1, 7);
    assert(!rac3_room_ready_here() && rac3_room_player_at(1)->ready);
    assert(rac3_room_toggle_ready() && rac3_room_ready_here());
    assert(!rac3_room_player_at(2) && !rac3_room_player_at(-1));
    assert(stage.players[0][1].sent == 7 && stage.players[0][0].sent == 4);
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* The game sends its memory card profile, "Player". Every screen reads the account's name. */
static void account_names(void) {
    setup();
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(gs()), 0, 0x200);
    memset(G(gs() + GS_CLIENT), -1, 16);

    for (int i = 0; i < 3; i++) {
        GREF(int16_t, at(GS_CLIENT, i)) = i != 0;
        GREF(int16_t, at(GS_STATE, i)) = STATE_JOINED;
        put_name(at(GS_NAME, i), "Player", RAC3_ROOM_NAME);
    }

    snprintf(room.m[0].name, sizeof room.m[0].name, "Skrunch #7F3A");
    snprintf(room.m[1].name, sizeof room.m[1].name, "Player #0B0B");
    rac3_room_frame();
    assert(!strcmp((const char*)G(at(GS_NAME, 0)), "Skrunch"));
    assert(!strcmp((const char*)G(at(GS_NAME, 1)), "Player #0B0B"));
    assert(!strcmp((const char*)G(at(GS_NAME, 2)), "Player #0B0B 2"));
    /* An older client asks for the profile's name. That changes nothing and keeps READY. */
    rac3_room_player edit = {.name = "Player", .ready = 1};

    assert(apply_slot(1, 0, &edit, EDIT_IDENTITY | EDIT_READY, 1));
    assert(stage.players[1][0].p.ready && !strcmp(stage.players[1][0].p.name, "Player #0B0B"));
    /* The account gets a name while the player is here, and an older host writes its own copy. */
    snprintf(net_login.name, sizeof net_login.name, "Player #7F3A");
    mp_net_player_label(20, "SixteenCharsName #0B0B");
    assert(!strcmp(net_login.name, "Player #7F3A"));
    mp_net_player_label(10, "Skrunch #7F3A");
    assert(!strcmp(net_login.name, "Skrunch"));
    put_name(at(GS_NAME, 0), "Player", RAC3_ROOM_NAME);
    room.host = 20;
    rac3_room_frame();
    assert(!strcmp((const char*)G(at(GS_NAME, 0)), "Skrunch"));
    assert(!strcmp((const char*)G(at(GS_NAME, 1)), "SixteenCharsNam"));
    assert(!strcmp((const char*)G(at(GS_NAME, 2)), "SixteenCharsN 2"));
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* The join request and a slot update leave with the account's name, for hosts that show them. */
static void sent_names(void) {
    const gaddr data = 0x52000;

    snprintf(net_login.name, sizeof net_login.name, "Skrunch");
    memset(G(data), 0, 0x80);
    GREF(uint8_t, data) = 2;
    GREF(uint8_t, data + 1) = CHANNEL_ROOM_JOIN_REQUEST;
    put32(G(data + 2), 2);
    put_name(data + 2 + 0x30, "Player", 16);
    put_name(data + 2 + 0x40, "Player 2", 16);
    repair_names(data, 2 + 0x58);
    assert(!strcmp((const char*)G(data + 2 + 0x30), "Skrunch"));
    assert(!strcmp((const char*)G(data + 2 + 0x40), "Skrunch 2"));
    memset(G(data), 0, 0x80);
    GREF(uint8_t, data) = 2;
    GREF(uint8_t, data + 1) = CHANNEL_SLOT_UPDATE;
    put_name(data + 2 + 7, "Player", 16);
    repair_names(data, 2 + 0x20);
    assert(!strcmp((const char*)G(data + 2 + 7), "Skrunch"));
    net_login.name[0] = 0;
}

static void join_errors(void) {
    const uint8_t detail[] = {0, 8, 'w', 'i', 'd', 't', 'h', ' ', '1', '6'};
    reader r = {detail, sizeof detail};

    lobby.join_waiting = 1;
    refusal(&srv, 14, &r);
    assert(dialog == 0x31 && GREF(int, NET_BLOCK + 0x634) == 4);
    refusal(&srv, 15, &r);
    assert(dialog == 0x28 && GREF(int, NET_BLOCK + 0x634) == 2 && !r.n);
    assert(strstr(notice, "width 16") && !srv.refusal[0]);
    lobby.join_waiting = 0;
    hub.state = 2;
    refusal(&hub, 15, &r);
    assert(hub.refusal[0] && !strcmp(hub.refusal, notice));
}

/* STATE and LOADING each carry exactly two bytes after the party opcode. */
static void expect_control(reader* r, int op, int first, int second) {
    assert(r->n >= 8 && mp_net_rd_i32(r) == 4);
    assert(mp_net_rd_u8(r) == PACKET_PARTY && mp_net_rd_u8(r) == op);
    assert(mp_net_rd_u8(r) == first && mp_net_rd_u8(r) == second);
}

/* The staging advert must be the last packet, including on a legacy server. */
static void expect_advert(reader* r) {
    const int32_t bytes = mp_net_rd_i32(r);

    assert(bytes > 2 && (size_t)bytes == r->n);
    assert(mp_net_rd_u8(r) == PACKET_PARTY && mp_net_rd_u8(r) == PARTY_ADVERT);
}

static void load_controls(void) {
    setup();
    assert(PARTY_STATE == 15 && PARTY_LOADING == 16);
    srv.out_len = srv.partial = 0;
    srv.stream->blocked = 1;
    mp_net_loading(1);
    mp_net_loading(0);
    assert(!srv.out_len); /* legacy server */
    publish_match();
    reader legacy = {srv.out, srv.out_len};

    expect_advert(&legacy);
    srv.out_len = 0;
    room.host = 20;
    uint8_t announcement[] = {0, 0, 0, 20, RELAY_KINDS, 1};

    assert(mp_net_enqueue(PACKET_RELAY, (reader){announcement, sizeof announcement}));
    dme_deliver();
    assert(room.controls && room.m[1].kinds);
    publish_match();
    assert(!srv.out_len); /* Only the host publishes STATE. */
    mp_net_loading(1);
    mp_net_loading(1);
    mp_net_loading(0);
    mp_net_loading(0);
    reader r = {srv.out, srv.out_len};

    expect_control(&r, PARTY_LOADING, 0, 120);
    expect_control(&r, PARTY_LOADING, 0, 0);
    assert(!r.n && srv.partial == srv.out_len);
    srv.stream->blocked = 0;
    mp_net_link_flush(&srv);
    mp_net_party_gone();
}

static void timing(void) {
    setup();
    server_clock = (struct net_server_clock_state){.probe = 10};
    uint8_t response[16] = {0};

    response[7] = 10;
    response[15] = 50;
    assert(!mp_net_clock_reply((reader){response, 16}, 2000));
    assert(!server_clock.accepted);
    server_clock.probe = 10;
    assert(mp_net_clock_reply((reader){response, 16}, 30));
    assert(!server_clock.known && server_clock.offset == 30);
    assert(!mp_net_clock_reply((reader){response, 16}, 31));
    response[7] = server_clock.probe = 40;
    response[15] = 80;
    assert(mp_net_clock_reply((reader){response, 16}, 60));
    assert(server_clock.known && server_clock.offset == 30 && GREF(int, latency(1)) == 10);
    assert(GREF(int, latency(1) + 400) == 2);
    mp_net_party_gone();
    assert(GREF(int, latency(1) + 400) == 0);
}

/* The ANNOUNCEMENTS screen prints record i >> 1 for each i below the count, so the texts it
 * shows go out in one record; settings and tips keep records of their own. */
static void news_records(void) {
    setup();
    news_texts[0] = "";
    news_texts[1] = "Welcome";
    news_texts[2] = "{TIP}Jump";
    news_texts[3] = "Second";
    news_texts[4] = "{RATCHET3_LOBBY_SETTINGS}1";
    lobby_queued = 0;
    lobby.news_type = 0x4C;
    mp_net_lobby_reply_news();
    assert(lobby_queued == 3);
    const char* expect[] = {"{RATCHET3_LOBBY_SETTINGS}1", "Welcome Second", "{TIP}Jump"};

    for (int i = 0; i < 3; i++) {
        const uint8_t* record = lobby_queue[i].bytes + 2;

        assert(lobby_queue[i].bytes[1] == 0x4D && get32(record + M_STATUS) == M_SUCCESS);
        assert(!strcmp((const char*)record + 0x20, expect[i]));
        assert(get32(record + 0x408) == (i == 2));
    }

    memset(news_texts, 0, sizeof news_texts);
    lobby_queued = 0;
    mp_net_lobby_reply_news();
    assert(lobby_queued == 1 && get32(lobby_queue[0].bytes + 2 + M_STATUS) == M_NO_RESULT);
    lobby_queued = 0;
}

/* Even a complete advert must fit the game's option and world report fields. */
static void test_advert_fields(void) {
    uint8_t bytes[ADVERT_BASE + 1] = {ADVERT_VERSION};

    put32(bytes + 1, 1);
    put32(bytes + 5, 24);
    put32(bytes + 9, M_WORLD_LOBBY);
    put32(bytes + 13, (12 << 24) | 255);
    put32(bytes + 17, 2);
    put32(bytes + 29, (16 << 3) | (2 << 11));
    put32(bytes + 33, 3);
    put32(bytes + 37, 4);
    game_advert ad;
    reader r = {bytes, sizeof bytes};

    assert(mp_net_advert_read(&ad, &r, ADVERT_BASE) && r.n == 1);
    assert(ad.max_players == 24 && ad.skill == ((12 << 24) | 255));
    const int invalid[][2] =
        {{1, -1},
         {1, 25},
         {5, 0},
         {5, 25},
         {9, -1},
         {9, 56},
         {13, 256},
         {13, 13 << 24},
         {13, -1},
         {17, -1},
         {17, 3},
         {29, 0},
         {29, 17 << 3},
         {29, (3 << 11) | 8},
         {29, 0x100 | 8},
         {33, 4},
         {37, 5}};

    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        uint8_t copy[sizeof bytes];

        memcpy(copy, bytes, sizeof copy);
        put32(copy + invalid[i][0], invalid[i][1]);
        r = (reader){copy, sizeof copy};
        assert(!mp_net_advert_read(&ad, &r, ADVERT_BASE) && r.n == 1 && !ad.max_players);
    }

    for (int i = 105; i < ADVERT_BASE; ++i) {
        bytes[i] = 1;
        r = (reader){bytes, sizeof bytes};
        assert(!mp_net_advert_read(&ad, &r, ADVERT_BASE));
        bytes[i] = 0;
    }
}

static void staging_edits(void) {
    setup();
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x50000), 0, 0x200);
    memset(G(0x500E0), -1, 16);

    for (int i = 0; i < 3; i++) {
        GREF(int16_t, at(GS_CLIENT, i)) = i != 0;
        GREF(int32_t, at(0x150, i)) = 100 + i;
        GREF(char, at(GS_NAME, i)) = 'A' + i;
    }

    read_members();
    read_slots();
    host_frame();
    rac3_room_player edit = {.team = 1, .skin = 8, .ready = 1};

    assert(apply_slot(1, 1, &edit, EDIT_TEAM, 1));
    edit.team = 0;
    assert(apply_slot(1, 1, &edit, EDIT_SKIN | EDIT_READY, 2));
    assert(!stage.players[1][1].p.ready);
    assert(!apply_slot(1, 1, &edit, 0, 3));
    assert(!apply_slot(1, 1, &edit, EDIT_TEAM, 1));
    assert(GREF(int16_t, at(GS_TEAM, 2)) == 1 && GREF(int16_t, at(GS_SKIN, 2)) == 8);
    assert(!GREF(int16_t, at(GS_SKIN, 1)));
    assert(apply_slot(1, 0, &edit, EDIT_READY, 1) && !rac3_room_start());
    assert(apply_slot(1, 1, &edit, EDIT_READY, 3) && rac3_room_start());
    GREF(int16_t, at(GS_STATE, 0)) = 7;
    assert(!apply_slot(1, 1, &edit, EDIT_TEAM, 4));
    stage.results = 1;
    rac3_room_frame();
    assert(rac3_room_phase() == RAC3_ROOM_RESULTS);

    /* A slot whose name the host sent empty gets its player's. */
    memset(G(at(GS_NAME, 1)), 0, RAC3_ROOM_NAME);
    rac3_room_frame();
    assert(GREF(char, at(GS_NAME, 1)) != 0);
    assert(!strcmp((const char*)G(at(GS_NAME, 1)), stage.players[1][0].p.name));
    GREF(int16_t, at(GS_STATE, 0)) = STATE_JOINED;
    rac3_room_frame();
    assert(!stage.results && rac3_room_phase() == RAC3_ROOM_STAGING);
    GREF(int32_t, gs() + GS_MATCH_START) = 5000;
    GREF(int32_t, NET_CLOCK) = 1250;
    GREF(int16_t, at(GS_STATE, 0)) = 7;
    assert(rac3_room_countdown() == 4);
    room.controls = 1;
    mp_net_link_flush(&srv);
    assert(!srv.out_len);
    srv.stream->blocked = 1;
    mp_net_party_frame();
    assert(room.started && room.loading && srv.partial == srv.out_len);
    mp_net_party_frame();
    dme.heroes_ready = 1;
    mp_net_party_frame();
    mp_net_party_frame();
    assert(!room.loading);
    reader start = {srv.out, srv.out_len};

    expect_control(&start, PARTY_STATE, 1, 0);
    expect_control(&start, PARTY_LOADING, 0, 120);
    expect_control(&start, PARTY_LOADING, 0, 0);
    assert(!start.n);
    srv.stream->blocked = 0;
    mp_net_link_flush(&srv);
    uint8_t late_request[REQUEST_LEGACY_BYTES] = {REQUEST_SLOT};
    const unsigned before = dme.drops;

    rac3_room_receive(RELAY_ROOM_REQUEST, 20, late_request, sizeof late_request);
    assert(dme.drops == before + 1 && GREF(int16_t, at(GS_STATE, 0)) == 7);
    /* Game Over brings the menu level back while the START sentinel stays up. The match
     * ended with its map, so the server ends its integrity votes before staging returns. */
    overlay = 40;
    mp_net_party_frame();
    assert(room.started && room.played);
    overlay = 39;
    mp_net_party_frame();
    reader staging = {srv.out, srv.out_len};

    expect_control(&staging, PARTY_STATE, 0, 0);
    expect_advert(&staging);
    assert(!room.started);
    GREF(int16_t, at(GS_STATE, 0)) = STATE_JOINED;
    mp_net_party_frame();
    assert(!room.started && !room.played);
    assert(lobby.own.roster.count == 3 && !strcmp(lobby.own.roster.name[2], "C"));
    srv.out_len = 0;
    /* The staging fixture has no map picker. Supply its first map and eight slots. */
    lobby.own.max_players = 8;
    lobby.own.field3 = 1 << 3;
    srv_advert(&lobby.own);
    reader r = {srv.out, srv.out_len};

    assert(r.n <= 512 && mp_net_advert_read(&lobby.games[0].ad, &r, r.n));
    srv.out_len = 0;
    lobby.games[0].world = M_WORLD_LISTED;
    lobby.games_count = 1;
    lobby_queued = 0;
    uint8_t req[0x2C] = {1};

    lobby_reply_players(req, M_WORLD_LISTED);
    assert(lobby_queued == 3 && get32(lobby_queue[2].bytes + 2 + M_BODY) == 102);
    assert(!get32(lobby_queue[1].bytes + 2 + 0x144) && get32(lobby_queue[2].bytes + 2 + 0x144));
    lobby_reply_players(req, M_WORLD_LISTED + 1);
    assert(lobby_queued == 4 && get32(lobby_queue[3].bytes + 2 + M_STATUS) == M_GAME_NOT_FOUND);
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* Run the late PlayerData path after a release has arrived. An empty slot
 * or a PlayerData object without its NetPlayer binding cannot count as a hero. */
static void late_hero(void) {
    setup();
    overlay = 40;
    room.host = 20;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x50000), 0, 0x200);
    memset(G(0x500E0), -1, 16);
    GREF(gaddr, ATTACH_CALLBACK) = 1;
    GREF(int, NET_BLOCK + 12) = 1;
    GREF(int16_t, at(GS_STATE, 0)) = 8;

    for (int slot = 0; slot < 2; slot++) {
        const int i = obj_new(1 + slot, 1, slot, slot, 2);

        assert(i >= 0);
        GREF(int16_t, at(GS_CLIENT, slot)) = slot;
        GREF(int, objs[i].data + PLAYER_SLOT) = slot;
        const gaddr p = net_player(slot);

        GREF(int, p) = slot;
        GREF(gaddr, p + 4) = objs[i].data;
        GREF(int16_t, p + 0x1A2) = !slot;
    }

    GREF(gaddr, mp_net_map_players()) = 0x60000;
    GREF(gaddr, 0x62558) = net_player(0);
    assert(!mp_net_obj_reconcile() && dme.held_start && GREF(int16_t, at(GS_STATE, 0)) == 7);
    assert(!event_count && GREF(int, gs() + GS_PLAYERS) == 2);
    GREF(int16_t, net_player(1) + 0x1A2) = 1;
    assert(mp_net_obj_reconcile() && !dme.held_start && GREF(int16_t, at(GS_STATE, 0)) == 8);
    assert(mp_net_obj_reconcile() && event_count == 1 && events[0] == 100);
    mp_net_party_gone();
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
}

/* The new host keeps its hero's map index until the match actually ends.
 * Slot zero belongs to that host in the next staging room. */
static void migration(void) {
    setup();
    room.host = 20;
    room.started = 1;
    const int i = obj_new(33, 0, -1, 1, 4);

    assert(i == 0);
    GREF(gaddr, SETTINGS) = objs[i].data;
    memset(G(gs() + 0xE0), -1, 16);
    GREF(int16_t, at(GS_CLIENT, 1)) = 0;
    GREF(int16_t, at(GS_STATE, 0)) = 8;
    GREF(int16_t, at(GS_STATE, 1)) = 8;
    const uint8_t change[] = {PARTY_HOST_CHANGED, 0, 0, 0, 10, 0, 0, 0, 1};

    dme.cb_host = 0;
    srv.out_len = 0;
    assert(mp_net_enqueue(PACKET_PARTY, (reader){change, sizeof change}));
    dme_deliver();
    const uint8_t decline[] = {0, 0, 0, 4, PACKET_PARTY, PARTY_HOST_CHANGED, 1, 0};

    assert(room.host == 20 && !event_count && srv.out_len == sizeof decline);
    assert(!memcmp(srv.out, decline, sizeof decline));
    dme.cb_host = 4;
    assert(mp_net_enqueue(PACKET_PARTY, (reader){change, sizeof change}));
    dme_deliver();
    assert(room.host == 10 && room.epoch == 1 && room.count == 2 && publisher(i, 10));
    assert(event_count == 2 && events[0] == 102 && events[1] == 101);
    const uint8_t left[] = {PARTY_LEFT, 0, 0, 0, 20};

    assert(mp_net_enqueue(PACKET_PARTY, (reader){left, sizeof left}));
    dme_deliver();
    assert(room.count == 1 && event_count == 3 && events[2] == -1);
    assert(GREF(int16_t, at(GS_CLIENT, 1)) == 0 && GREF(int16_t, at(GS_CLIENT, 0)) == -1);
    GREF(int16_t, at(GS_STATE, 0)) = 0;
    GREF(int16_t, at(GS_STATE, 1)) = STATE_JOINED;
    mp_net_party_frame();
    assert(!room.started && GREF(int16_t, at(GS_CLIENT, 0)) == 0);
    assert(GREF(int16_t, at(GS_CLIENT, 1)) == -1);
    mp_net_party_gone();
}

/* A host that leaves the staging room hands it on. Its departure must not start the match. */
static void staging_host_left(void) {
    setup();
    room.host = 20;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x50000), 0, 0x200);
    memset(G(0x500E0), -1, 16);
    GREF(int16_t, at(GS_CLIENT, 0)) = 1;
    GREF(int16_t, at(GS_CLIENT, 1)) = 0;
    const uint8_t change[] = {PARTY_HOST_CHANGED, 0, 0, 0, 10, 0, 0, 0, 1};
    const uint8_t left[] = {PARTY_LEFT, 0, 0, 0, 20};

    native_departure = 1;
    assert(mp_net_enqueue(PACKET_PARTY, (reader){change, sizeof change}));
    assert(mp_net_enqueue(PACKET_PARTY, (reader){left, sizeof left}));
    dme_deliver();
    native_departure = 0;
    assert(room.host == 10 && room.count == 1 && !mp_net_match_locked());
    assert(GREF(int16_t, at(GS_CLIENT, 0)) == 0 && GREF(int16_t, at(GS_CLIENT, 1)) == -1);
    mp_net_party_frame();
    assert(!room.started);
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* A member the server holds a slot for is away, and nobody takes a state that names it. */
static void away_state(void) {
    setup();
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x50000), 0, 0x200);
    memset(G(0x500E0), -1, 16);
    GREF(int16_t, at(GS_CLIENT, 0)) = 0;
    GREF(int16_t, at(GS_CLIENT, 1)) = 1;
    read_members();
    read_slots();
    host_frame();
    uint8_t bytes[STATE_BYTES];
    const int both = pack(bytes);

    assert(bytes[STATE_COUNT_AT] == 2);
    room.m[1].away = 1;
    read_members();
    assert(pack(bytes) == both - STATE_PLAYER_BYTES - 8);
    assert(bytes[STATE_COUNT_AT] == 1 && bytes[STATE_HEADER_BYTES + RECORD_CLIENT] == 0);
    assert(get32(bytes + STATE_HEADER_BYTES + STATE_PLAYER_BYTES) == 10);
    room.m[1].away = 0;
    read_members();
    assert(pack(bytes) == both && bytes[STATE_COUNT_AT] == 2);
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

static void snapshot(void) {
    setup();
    const int i = obj_new(33, 0, -1, 0, 4);

    assert(i == 0);
    GREF(gaddr, SETTINGS) = objs[i].data;
    GREF(int, gs() + 0x180) = 8;
    assert(!obj_send(i, 20) && get32(objs[i].sent + 0x180) == 0);
    assert(!obj_send(i, 0) && get32(objs[i].sent + 0x180) == 8);
    assert(!publisher(i, 20));
    room.host = 20;
    assert(!publisher(i, 10));
    mp_net_obj_host(10);
    assert(publisher(i, 20) && !objs[i].revision);
    uint8_t bytes[16 + 0x1A4 + 4] = {0};

    bytes[3] = 33;
    memset(bytes + 8, 0xFF, 4);
    bytes[15] = 1;
    memset(bytes + 16 + 0xE0, 0xFF, 16);
    bytes[16 + 0x180] = 3;
    bytes[sizeof bytes - 1] = 5;
    reader r = {bytes, sizeof bytes};

    mp_net_obj_receive(RELAY_OBJECT, 20, &r);
    assert(objs[i].revision == 5 && GREF(int, gs() + 0x180) == 3);
    bytes[16 + 0x180] = 7;
    bytes[sizeof bytes - 1] = 4;
    r = (reader){bytes, sizeof bytes};
    mp_net_obj_receive(RELAY_OBJECT, 20, &r);
    assert(dme.drops == 1 && GREF(int, gs() + 0x180) == 3);

    /* A settings broadcast from before a leave can reach us after LEFT. */
    bytes[sizeof bytes - 1] = 6;
    memset(bytes + 16 + 0xE0, 0xFF, 16);
    put16(bytes + 16 + 0xE0, 1);
    put16(bytes + 16 + 0xE2, 2);
    put16(bytes + 16 + 0xF0, 7);
    r = (reader){bytes, sizeof bytes};
    mp_net_obj_receive(RELAY_OBJECT, 20, &r);
    assert(dme.drops == 2 && objs[i].revision == 5);
    put16(bytes + 16 + 0xE2, 0);
    r = (reader){bytes, sizeof bytes};
    mp_net_obj_receive(RELAY_OBJECT, 20, &r);
    assert(objs[i].revision == 6 && GREF(int, gs() + 0x180) == 7);
    mp_net_party_gone();
}

/* Exercise the companion parsers with a simulated ninth player. No
 * partial scores may escape to the map before a valid matching end. */
static void wide_results(void) {
    setup();
    width = room.capacity = 9;
    room.started = 1;
    room.host = 20;
    overlay = 40;
    uint8_t wide[15] = {0, 0, 0, 20, RELAY_MATCH_END_WIDE, 9, 42};
    uint8_t end[5 + 2 + END_MESSAGE_BYTES] = {0, 0, 0, 20, RELAY_ROOM_PACKET, 2, 5};

    end[7 + END_MESSAGE_COMMAND] = END_MESSAGE_SCORES;
    assert(mp_net_enqueue(PACKET_RELAY, (reader){wide, sizeof wide - 1}));
    assert(mp_net_enqueue(PACKET_RELAY, (reader){end, sizeof end}));
    dme_deliver();
    assert(!event_count && dme.drops == 2);
    assert(mp_net_enqueue(PACKET_RELAY, (reader){wide, sizeof wide}));
    dme_deliver();
    assert(dme.scores.from == 20 && !event_count);
    mp_net_scores_clear();
    assert(mp_net_enqueue(PACKET_RELAY, (reader){end, sizeof end}));
    dme_deliver();
    assert(!event_count && dme.drops == 4);
    /* A host's movement can cross the reliable score pair in either direction. */
    srv.state_relay = dme.state_generation = dme.heroes_ready = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    uint8_t movement[48] = {[3] = 1, [11] = 20, [12] = RELAY_TYPED, [13] = 128, [14] = 2, [15] = 9};

    assert(mp_net_enqueue(PACKET_RELAY, (reader){wide, sizeof wide}));
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){movement, sizeof movement}));
    assert(mp_net_enqueue(PACKET_RELAY, (reader){end, sizeof end}));
    dme_deliver();
    assert(event_count == 3 && events[0] == 9 && events[1] == 102 && events[2] == 5);
    assert(!dme.scores.from);
    srv.state_relay = 0;
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
    width = room.capacity = 8;
    mp_net_party_gone();
}

static void lobby_selection(void) {
    assert(mp_net_max_players() == RAC3_ROOM_LIMIT);
    assert(net_host_max_players(4) == 4 && net_host_max_players(24) == RAC3_ROOM_LIMIT);
    /* Hub order changed after the city picker opened. Resolve the saved
     * location against the server ids the game actually saw. */
    hub.login = LOGIN_READY;
    hub.stream = srv.stream;
    net_login.picked = net_login.region = 1;
    lobby.city_count = lobby.regions_count = 2;
    lobby.regions[0].id = lobby.city_ids[1] = 11;
    lobby.regions[1].id = lobby.city_ids[0] = 22;
    GREF(int32_t, NET_BLOCK + 0x70) = 40;
    assert(select_city(0) && net_login.picked == 1 && srv.stream != NULL);
    assert(select_city(40) && net_login.picked == 1 && srv.stream != NULL);
    hub.stream = NULL;
    hub.login = LOGIN_OFFER;

    /* Simulate extra settings rows without enabling wider rooms. */
    setup();
    width = room.capacity = 10;
    room.count = 5;

    for (int i = 2; i < room.count; i++) {
        room.m[i] = (member){.id = i + 20, .index = i};
    }

    GREF(gaddr, SETTINGS) = 0x50000;

    for (int i = 0; i < width; i++) {
        GREF(int16_t, at(GS_CLIENT, i)) = i < 8 ? 1 + i / 2 : 0;
        GREF(int16_t, at(GS_STATE, i)) = STATE_JOINED;
        GREF(int32_t, at(0x150, i)) = 100 + i;
    }
    /* The last two compacted rows are two local controllers of the same
     * console. READY and the picker must follow the secondary row past eight. */
    read_members();
    read_slots();
    host_frame();
    assert(rac3_room_my_row(0) == 8 && rac3_room_my_row(1) == 9);
    assert(rac3_room_row_slot(9) == 9);
    rac3_room_skin_local(1, 8);
    /* START waits for the guests only: the host's two players count as ready. */
    assert(rac3_room_ready_count() == 2);
    assert(rac3_room_toggle_ready());
    assert(GREF(int16_t, at(GS_SKIN, 9)) == 8 && GREF(int16_t, at(GS_STATE, 9)) == STATE_READY);
    assert(GREF(int16_t, at(GS_STATE, 8)) == STATE_READY);
    /* A console's first seat goes by the server's name, its second by its own. */
    snprintf(room.m[0].name, sizeof room.m[0].name, "Guest host");
    strcpy((char*)G(at(0, 8)), "host");
    strcpy((char*)G(at(0, 9)), "couch");
    const lobby_roster rows = active_roster();

    assert(rows.count == 8 && rows.account[0] == 108 && rows.account[1] == 109);
    assert(!strcmp(rows.name[0], "Guest host") && !strcmp(rows.name[1], "couch"));
    width = room.capacity = 8;
    GREF(gaddr, SETTINGS) = 0;
    mp_net_party_gone();
}

/* A bad ordinal must neither reach func_00152FB8 nor touch its scratch.
 * A valid short sample must leave no bytes from the previous datagram. */
static void relay_authority(void) {
    setup();
    overlay = 41;
    dme.heroes_ready = 1;
    const gaddr scratch = 0x52000;

    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x50000), 0, 0x200);
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    GREF(gaddr, RAC3_MADDR(0x001A2A58u) - 0x290) = scratch;
    memset(G(scratch), 0xA5, 0x98);
    uint8_t pad[39] = {0, 0, 0, 20, RELAY_ROOM_PACKET, 2, 9};

    pad[30] = 2;
    assert(mp_net_enqueue(PACKET_RELAY, (reader){pad, sizeof pad}));
    dme_deliver();
    assert(!event_count && dme.drops == 1 && GREF(uint8_t, scratch + 0x97) == 0xA5);
    GREF(int16_t, 0x500E8) = 1;
    assert(mp_net_enqueue(PACKET_RELAY, (reader){pad, sizeof pad}));
    dme_deliver();
    assert(event_count == 1 && !GREF(uint8_t, scratch + 0x97));
    uint8_t command[30] = {2, 0, 4};

    assert(mp_validate_sender(1, command, sizeof command, 1, 0));
    command[2] = 2;
    assert(!mp_validate_sender(1, command, sizeof command, 1, 0));
    uint8_t spawn[34] = {2, 7};

    put32(spawn + 2, 32);
    put32(spawn + 6, 1);
    put32(spawn + 14, 0x12000001);
    put32(spawn + 22, 0x109F);
    assert(!mp_validate_unit_class(41, 0x109F));
    GREF(int, unit_classes[1]) = 0x109F;
    GREF(gaddr, unit_classes[1] + 12) = 1;
    const gaddr list = SETTINGS + 0x6980 + 0x69c;

    GREF(gaddr, list) = 0x70000;
    GREF(gaddr, list + 8) = 0x70100;
    GREF(int16_t, 0x700AA) = 0x109F;
    assert(mp_validate_sender(1, spawn, sizeof spawn, 1, 0));
    put32(spawn + 26, 1);
    assert(!mp_validate_sender(1, spawn, sizeof spawn, 1, 0));
    /* Any console destroys a unit it sees die (func_L39_0066C470), and a
     * Shock Droid's target sends its updates; only the header names the sender. */
    uint8_t other[26] = {2, 7};

    put32(other + 2, 24);
    put32(other + 6, 1);
    put32(other + 10, 2);
    put32(other + 14, 0x02000005);
    put32(other + 22, 0x02000005);
    assert(mp_validate_sender(1, other, sizeof other, 1, 0));
    put32(other + 10, 1);
    put32(other + 22, 0x32000001);
    assert(mp_validate_sender(1, other, sizeof other, 1, 0));
    assert(!mp_validate_sender(1, other, sizeof other, 2, 0));
    put32(other + 10, 6);
    put32(other + 22, 1);
    assert(mp_validate_sender(1, other, sizeof other, 1, 0));
    GREF(gaddr, RAC3_MADDR(0x001A2A58u) - 0x290) = 0;
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
    mp_net_party_gone();
}

/* Test the three guest entry points against a datagram service that can decline any send. */
static uint8_t state_body[STATE_BODY_MAX];
static size_t state_size;
static int state_writable, state_calls;

static int capture_state(const uint8_t* body, size_t length) {
    assert(length <= sizeof state_body);
    memcpy(state_body, body, length);
    state_size = length;
    state_calls++;

    return state_writable;
}

static size_t receive_state(uint8_t* body, size_t capacity, unsigned* drops) {
    assert(capacity >= state_size);
    *drops = 0;
    const size_t n = state_size;

    memcpy(body, state_body, n);
    state_size = 0;

    return n;
}

static void start_state(uint32_t generation) {
    uint8_t bytes[4];

    state_word(bytes, generation);
    reader r = {bytes, sizeof bytes};

    on_frame(PACKET_STATE_GENERATION, &r);
}

/* func_L39_005FBF18 keeps the local player even when movement is still in flight.
 * The next room must start with an empty transport window. */
static void offline_player(void) {
    setup();
    overlay = 40;
    width = 16;
    wide_kept = 0;
    const gaddr hero = 0x62000, np = 0x68000, data = 0x69000;
    const gaddr players = mp_net_map_players();

    GREF(gaddr, players) = hero;
    GREF(uint8_t, hero + HERO_LOCAL) = 1;
    GREF(gaddr, hero + HERO_NET) = np;
    GREF(gaddr, np + NET_PLAYER_DATA) = data;
    GREF(int16_t, np + NET_PLAYER_REMOVAL) = 1;
    GREF(int32_t, KEPT_REMOVALS) = 1;
    GREF(int32_t, NET_BLOCK + 8) = 0;
    GREF(int32_t, NET_BLOCK + 0x170) = 0;
    memset(G(data), 0xA5, PLAYER_DATA_BYTES);
    room.started = dme.heroes_ready = srv.state_relay = 1;
    start_state(123);
    const uint8_t bytes[48] =
        {[3] = 123, [7] = 1, [11] = 20, [12] = RELAY_TYPED, [14] = 2, [15] = 9};
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){bytes, sizeof bytes}));
    assert(dme.queued == 1 && dme.movement[1].seen);
    mp_net_party_gone();
    assert(!dme.queued && !dme.state_generation && !dme.movement[1].seen);
    assert(GREF(gaddr, np + NET_PLAYER_DATA) == KEPT_PLAYER_DATA);
    assert(!memcmp(G(KEPT_PLAYER_DATA), G(data), PLAYER_DATA_BYTES));
    assert(!GREF(int16_t, np + NET_PLAYER_REMOVAL) && !GREF(int32_t, KEPT_REMOVALS));
    assert(GREF(int32_t, NET_BLOCK + 0x170) && GREF(uint8_t, NET_BLOCK + 0x168));
    /* Slots 8 and up go with the conversion: settings copied, the room's width kept. */
    assert(wide_kept == 1 && wide_held && width == 16);
    width = 8;
    wide_held = 0;
    GREF(int32_t, NET_BLOCK + 0x170) = GREF(uint8_t, NET_BLOCK + 0x168) = 0;
    GREF(gaddr, players) = 0;
    overlay = 39;
    srv.state_relay = 0;
}

static void state_sends(void) {
    setup();
    const gaddr pad = 0x52000;

    memset(G(pad), 0, DME_PACKET_MAX);
    srv.out_len = srv.partial = srv.head = 0;
    openrac_online.state_send = capture_state;
    start_state(123);
    assert(!dme.state_generation);
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(!state_calls && srv.out[4] == PACKET_RELAY && srv.out[9] == RELAY_ROOM_PACKET);
    srv.out_len = 0;
    srv.state_relay = 1;
    start_state(123);
    state_writable = 1;
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(state_calls == 1 && state_size == 48 && !srv.out_len);
    assert(state_body[3] == 123 && state_body[7] == 1 && !state_body[11]);
    assert(
        state_body[12] == RELAY_TYPED && state_body[13] == 0x80 && state_body[14] == 2
        && state_body[15] == 9 && !memcmp(state_body + 16, G(pad), 32)
    );

    assert(!mp_func_0014CAB8(0, 0, 1, 2, 9, 32, pad));
    assert(state_body[11] == 20 && state_body[7] == 2 && !state_body[13]);
    state_writable = 0;
    assert(!mp_func_0014C950(0x80, 0, 1, 2, 9, 32, pad));
    assert(state_calls == 3 && srv.out_len == 53 && srv.out[4] == PACKET_RELAY_STATE);
    assert(!memcmp(srv.out + 5, state_body, state_size));
    assert(!mp_func_0014AD08(0x80, 0, 1, 9, 32, pad));
    assert(srv.out_len == 106 && state_body[7] == 4);
    assert(!memcmp(srv.out + 58, state_body, state_size));

    assert(!room.m[1].kinds);
    state_writable = 1;
    const int flags[] = {0x10, 0x40, 0x50, -64, -48};

    for (size_t i = 0; i < sizeof flags / sizeof *flags; ++i) {
        const size_t before = srv.out_len;

        assert(!mp_func_0014AD08(flags[i], 0, -1, 9, 32, pad));
        assert(srv.out[before + 4] == PACKET_RELAY && srv.out[before + 9] == RELAY_TYPED);
        assert(srv.out[before + 10] == (uint8_t)flags[i]);
    }

    for (int channel = 0; channel <= 19; ++channel) {
        if (channel != 9) {
            assert(!mp_func_0014AD08(0x80, 0, -1, channel, 32, pad));
        }
    }

    assert(!mp_func_0014C950(0x80, 0, 1, 1, 9, 32, pad));
    assert(!mp_func_0014AD08(0x80, 0, -1, 9, 31, pad));
    assert(!mp_func_0014AD08(0x80, 0, -1, 9, 511, pad));
    const size_t before = srv.out_len;

    assert(!mp_func_0014AD08(0x80, 0, -1, 9, 1200, pad));
    assert(srv.out[before + 4] == PACKET_RELAY && srv.out_len == before + 1213);
    assert(srv.out[before + 10] == 0xD0);
    assert(state_calls == 4);
    start_state(0);
    assert(!mp_func_0014AD08(0x80, 0, -1, 9, 32, pad));
    assert(state_calls == 4);
    openrac_online.state_send = NULL;
    srv.out_len = state_size = 0;
    srv.state_relay = 0;
    mp_net_party_gone();
}

/* The game's sequence rolls every 256 sends. Its wrap must not reset the transport filter. */
static void state_receive(void) {
    setup();
    overlay = 41;
    dme.heroes_ready = room.started = srv.state_relay = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = GREF(int16_t, 0x500E8) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    openrac_online.state_receive = receive_state;
    start_state(123);
    const uint8_t bytes[48] =
        {[3] = 123, [11] = 20, [12] = RELAY_TYPED, [13] = 128, [14] = 2, [15] = 9};
    memcpy(state_body, bytes, sizeof bytes);
    reader r = {state_body, sizeof bytes};

    state_word(state_body + 4, UINT32_MAX);
    state_size = r.n;
    mp_net_drain_state();
    assert(dme.queued == 1 && dme.last->state_sequence == UINT32_MAX);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r));
    assert(dme.queued == 1 && dme.drops == 1);
    state_word(state_body + 4, 0);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r));
    state_size = r.n;
    mp_net_drain_state();
    assert(dme.queued == 2 && !dme.last->state_sequence && dme.drops == 2);
    dme_deliver();
    assert(event_count == 2 && events[0] == 9 && events[1] == 9);
    state_word(state_body + 4, 2);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r));
    state_word(state_body + 4, 1);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r));
    assert(dme.queued == 1 && dme.last->state_sequence == 2);
    state_body[39] = 2;
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r));
    assert(dme.queued == 2);
    /* A new generation of the same match still delivers what already arrived. */
    start_state(124);
    dme_deliver();
    assert(!dme.queued && event_count == 4);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r) && !dme.queued);
    state_body[3] = 124;
    state_body[13] = 0xC0;
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r) && !dme.queued);
    state_body[13] = 0x80;
    state_body[15] = 7;
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r) && !dme.queued);
    state_body[15] = 9;
    state_body[11] = 42;
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r) && !dme.queued);
    state_body[11] = 20;
    dme.bytes = DME_QUEUE_BYTES;
    assert(!mp_net_enqueue(PACKET_RELAY_STATE, r));
    dme.bytes = 0;
    assert(mp_net_enqueue(PACKET_RELAY_STATE, r) && dme.queued == 1);
    dme_deliver();
    assert(event_count == 5 && events[4] == 9);
    struct state_window window = {0};

    for (unsigned i = 0; i < 1024; i++) {
        assert(state_accept(&window, UINT32_MAX - 300u + i, i & 1));
        assert(!state_accept(&window, UINT32_MAX - 300u + i, i & 1));
    }

    openrac_online.state_receive = NULL;
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
    srv.state_relay = 0;
    mp_net_party_gone();
}

/* Builds the 48-byte movement packet of session 20 that the bundle tests use. */
static size_t movement_packet(uint8_t* out, uint32_t generation, uint32_t sequence) {
    static const uint8_t bytes[48] =
        {[11] = 20, [12] = RELAY_TYPED, [13] = 128, [14] = 2, [15] = 9};
    memcpy(out, bytes, sizeof bytes);
    state_word(out, generation);
    state_word(out + 4, sequence);
    out[NUMBER_BYTE] = (uint8_t)sequence;

    return sizeof bytes;
}

/* Delivers a bundle of packets `first` to `last` with one ack of this console's own movement. */
static void bundle_arrives(uint32_t generation, uint32_t first, uint32_t last, uint32_t acked) {
    memset(state_body, 0, 5);
    state_body[4] = 1;
    state_word(state_body + 5, 0);
    state_word(state_body + 9, generation);
    state_word(state_body + 13, acked);
    size_t n = 17;

    for (uint32_t i = first; i <= last; i++) {
        state_body[n] = 0;
        state_body[n + 1] = (uint8_t)movement_packet(state_body + n + 2, generation, i);
        n += 50;
    }

    state_size = n;
    mp_net_drain_state();
}

/* A datagram repeats what is not confirmed, both ways, and a new generation loses nothing. */
static void state_repeats(void) {
    setup();
    overlay = 41;
    dme.heroes_ready = room.started = srv.state_relay = srv.state_repeat = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = GREF(int16_t, 0x500E8) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + 9 * 4) = 1;
    openrac_online.state_receive = receive_state;
    openrac_online.state_send = capture_state;
    srv.out_len = srv.partial = srv.head = 0;
    state_writable = 1;
    start_state(5);
    const gaddr pad = 0x52000;

    memset(G(pad), 0, DME_PACKET_MAX);

    /* Three sends without an answer: the third datagram holds all three, oldest first. */
    for (int i = 0; i < 3; i++) {
        assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    }

    assert(state_size == 5 + 3 * 50 && !state_body[4] && state_body[6] == 48);
    assert(state_body[7 + 7] == 1 && state_body[57 + 7] == 2 && state_body[107 + 7] == 3);

    /* An ack removes the packet it names and those before it. Packets 1 and 2 are new here. */
    bundle_arrives(5, 1, 2, 2);
    assert(dme.queued == 2 && dme.state_repaired == 1 && !dme.state_doubles && !dme.drops);
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(state_size == 5 + 12 + 2 * 50 && state_body[4] == 1);
    assert(state_body[5 + 3] == 20 && state_body[5 + 7] == 5 && state_body[5 + 11] == 2);
    assert(state_body[17 + 2 + 7] == 3 && state_body[67 + 2 + 7] == 4);

    /* Packet 3 was lost: the next datagram repairs it and the repeats of 1 and 2 do nothing. */
    bundle_arrives(5, 1, 4, 4);
    assert(dme.queued == 4 && dme.state_repaired == 2 && dme.state_doubles == 2);
    assert(!dme.state_lost && !dme.drops && !repeats.count);

    /* What is gone for good is counted. */
    bundle_arrives(5, 7, 7, 4);
    assert(dme.queued == 5 && dme.state_lost == 2);

    /* A player joins: a packet of the last generation still counts until a newer one came. */
    start_state(6);
    bundle_arrives(5, 7, 8, 4);
    assert(dme.queued == 6 && !dme.drops);
    bundle_arrives(6, 1, 1, 4);
    assert(dme.queued == 7);
    bundle_arrives(5, 9, 9, 4);
    assert(dme.queued == 7 && !dme.drops);
    dme_deliver();
    assert(!dme.queued && event_count == 7);

    /* A cut bundle is refused whole. */
    bundle_arrives(6, 2, 3, 4);
    dme_deliver();
    movement_packet(state_body + 19, 6, 4);
    movement_packet(state_body + 69, 6, 5);
    state_size = 116;
    mp_net_drain_state();
    assert(!dme.queued && dme.drops == 1);

    /* Without UDP the unconfirmed packets go over TCP once, in order. */
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad) && !srv.out_len);
    state_writable = 0;
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(srv.out_len == 2 * 53 && srv.out[5 + 7] == 1 && srv.out[58 + 7] == 2);
    assert(repeats.count == 2 && repeats.over_tcp == 2);

    /* The next one goes alone, and UDP brings along what the server has not confirmed yet. */
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(srv.out_len == 3 * 53 && srv.out[2 * 53 + 5 + 7] == 3);
    mp_repeat_confirm(6, 1, 0);
    assert(repeats.count == 2 && repeats.over_tcp == 2);
    state_writable = 1;
    assert(!mp_func_0014AD08(-128, 0, -1, 9, 32, pad));
    assert(repeats.count == 3 && srv.out_len == 3 * 53);

    /* A match's end forgets everything. */
    start_state(0);
    assert(!repeats.count && !dme.movement[1].seen);
    bundle_arrives(6, 9, 9, 4);
    assert(!dme.queued);
    openrac_online.state_receive = NULL;
    openrac_online.state_send = NULL;
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
    srv.state_relay = srv.state_repeat = 0;
    srv.out_len = state_size = 0;
    mp_net_party_gone();
}

/* The hit claim of the player of slot 1 on that of slot 0, as session 20 sends it. */
static size_t claim_message(uint8_t* out) {
    struct claim c = {.shooter = 1, .weapon = HIT_BULLET, .number = 7, .damage = 2, .power = 2};

    out[0] = 2;
    out[1] = CHANNEL_HIT_CLAIM;
    memcpy(out + 2, &c, sizeof c);

    return 2 + sizeof c;
}

/* Delivers a message of session 20 as `packet`, stamped with `sequence` when it is a sample. */
static void event_arrives(int packet, uint32_t sequence, const uint8_t* message, size_t length) {
    uint8_t body[STATE_SAMPLE_MAX] = {0};
    size_t n = 0;

    if (packet == PACKET_RELAY_STATE) {
        state_word(body, 5);
        state_word(body + 4, sequence);
        n = 8;
    }

    state_word(body + n, 20);
    body[n + 4] = RELAY_TYPED;
    body[n + 5] = 0x50;
    memcpy(body + n + 6, message, length);
    assert(mp_net_enqueue(packet, (reader){body, n + 6 + length}));
}

/* Events go over TCP, and their copies with the movement. Each counts once, whichever is first. */
static void event_copies(void) {
    setup();
    overlay = 41;
    dme.heroes_ready = room.started = srv.state_relay = srv.state_repeat = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E0) = 0;
    GREF(int16_t, 0x500E2) = GREF(int16_t, 0x500E8) = 1;
    openrac_online.state_send = capture_state;
    srv.out_len = srv.partial = srv.head = 0;
    state_writable = 1;
    start_state(5);
    rac3_mp_hits_reset();
    GREF(gaddr, mp_net_map_players()) = 0x60000;
    GREF(uint8_t, 0x60000 + HERO_IS_LOCAL) = 1;

    uint8_t claim[2 + sizeof(struct claim)];
    const size_t length = claim_message(claim);

    /* UDP first, then TCP, and the same event sent twice on purpose. */
    event_arrives(PACKET_RELAY_STATE, 1, claim, length);
    assert(dme.queued == 1);
    event_arrives(PACKET_RELAY, 0, claim, length);
    assert(dme.queued == 1 && dme.events_first == 1);
    event_arrives(PACKET_RELAY, 0, claim, length);
    assert(dme.queued == 2);
    event_arrives(PACKET_RELAY_STATE, 2, claim, length);
    assert(dme.queued == 2 && dme.events_first == 1 && !dme.drops);

    /* A repeated copy is no new event. */
    event_arrives(PACKET_RELAY_STATE, 2, claim, length);
    assert(dme.queued == 2);
    dme_deliver();
    assert(!dme.queued && hits.count == 2);

    /* Nobody claims for another player. */
    const unsigned before = hits.count;

    claim[3] = 0;
    claim[2] = 1;
    event_arrives(PACKET_RELAY, 0, claim, length);
    dme_deliver();
    assert(hits.count == before);

    /* An event of this console goes both ways, and without UDP only over TCP. */
    claim_message(claim);
    mp_net_send_claim(20, claim + 2, length - 2);
    assert(repeats.count == 1 && state_size == 5 + 12 + 2 + 14 + length);
    assert(srv.out_len == 5 + 4 + 2 + length && srv.out[4] == PACKET_RELAY);
    srv.out_len = 0;
    state_writable = 0;
    mp_net_send_claim(20, claim + 2, length - 2);
    assert(repeats.count == 2 && srv.out_len == 5 + 4 + 2 + length);

    /* An older server has no copies. */
    srv.state_repeat = 0;
    srv.out_len = 0;
    mp_repeat_reset();
    event_arrives(PACKET_RELAY_STATE, 3, claim, length);
    assert(!dme.queued);
    start_state(0);
    rac3_mp_hits_reset();
    GREF(gaddr, mp_net_map_players()) = 0;
    openrac_online.state_send = NULL;
    GREF(gaddr, SETTINGS) = 0;
    overlay = 39;
    srv.state_relay = 0;
    srv.out_len = state_size = 0;
    mp_net_party_gone();
}

/* A bundle never grows past the datagram, past 32 packets or past half a second. */
static void repeat_limits(void) {
    uint8_t sample[STATE_SAMPLE_MAX] = {0}, out[STATE_BODY_MAX];

    mp_repeat_reset();

    for (uint32_t i = 1; i <= 40; i++) {
        state_word(sample, 1);
        state_word(sample + 4, i);
        mp_repeat_add(sample, 40, 1000);
    }

    assert(repeats.count == 32 && mp_repeat_pack(NULL, 0, out, sizeof out, 1000) == 5 + 27 * 42);
    assert(mp_repeat_pack(NULL, 0, out, sizeof out, 1499) == 5 + 27 * 42);
    mp_repeat_add(sample, 40, 1500);
    assert(mp_repeat_pack(NULL, 0, out, sizeof out, 1500) == 5 + 42 && repeats.count == 1);

    for (int i = 0; i < 4; i++) {
        mp_repeat_add(sample, STATE_SAMPLE_MAX, 1500);
    }

    assert(mp_repeat_pack(NULL, 0, out, sizeof out, 1500) == 5 + 2 * (2 + STATE_SAMPLE_MAX));
    mp_repeat_reset();
}

/* Part `flags` of movement packet `number`. */
static void add_part(uint32_t sequence, uint8_t number, uint8_t flags, int64_t now) {
    uint8_t sample[48];

    movement_packet(sample, 1, sequence);
    sample[NUMBER_BYTE] = number;
    sample[FLAGS_BYTE] = flags;
    mp_repeat_add(sample, sizeof sample, now);
}

/* A packet with more ticks takes the place of its parts, and answers tell of a line that fills up. */
static void repeat_parts(void) {
    mp_repeat_reset();

    /* The first part ends with a state, which no other has. */
    add_part(1, 7, FLAGS_PART | FLAGS_FULL, 0);
    add_part(2, 7, FLAGS_PART, 0);
    add_part(3, 7, FLAGS_PART | FLAGS_SEAT, 0);
    add_part(4, 7, FLAGS_PART, 0);
    assert(repeats.count == 3 && repeats.sample[1].bytes[7] == 3);
    add_part(5, 7, 0, 0);
    assert(repeats.count == 3 && repeats.sample[2].bytes[7] == 5);
    add_part(6, 8, FLAGS_PART, 0);
    assert(repeats.count == 4);

    /* An ack of a part that is gone still counts for all before it. */
    mp_repeat_confirm(1, 4, 20);
    assert(repeats.count == 2 && repeats.sample[0].bytes[7] == 5);
    assert(!repeats.best_ms);
    mp_repeat_confirm(1, 6, 20);
    assert(!repeats.count && repeats.best_ms == 20 && !mp_repeat_crowded(20));

    /* One late answer is only a spike, late ones for a while are a line that fills up. */
    for (uint32_t i = 0; i < 3; i++) {
        assert(!mp_repeat_crowded(1000 + 100 * i));
        add_part(7 + i, 9, 0, 1000 + 100 * i);
        mp_repeat_confirm(1, 7 + i, 1100 + 100 * i);
    }

    assert(mp_repeat_crowded(1300) && !mp_repeat_crowded(1300 + CROWDED_FIRST_MS));
    assert(!repeats.best_ms);

    /* Such a line gets no old packets again. */
    uint8_t out[STATE_BODY_MAX];

    add_part(11, 9, 0, 1500);
    add_part(12, 10, 0, 1500 + CROWDED_REPEAT_MS);
    assert(mp_repeat_pack(NULL, 0, out, sizeof out, 1500 + CROWDED_REPEAT_MS) == 5 + 2 + 48);
    mp_repeat_confirm(1, 12, 1700);

    /* Without a new answer for a while TCP takes over. */
    add_part(13, 11, 0, 2000);
    assert(!mp_repeat_unanswered(2000));
    add_part(14, 12, 0, 2000 + UNANSWERED_MS);
    assert(mp_repeat_unanswered(2000 + UNANSWERED_MS));
    mp_repeat_reset();
}

static void relay_limits(void) {
    setup();
    uint8_t bytes[RELAY_MAX + 5] = {0, 0, 0, 20, RELAY_OBJECT};

    assert(mp_net_enqueue(PACKET_RELAY, (reader){bytes, sizeof bytes}));
    assert(dme.drops == 1 && !dme.first);
    assert(mp_net_enqueue(PACKET_RELAY, (reader){bytes, sizeof bytes - 1}));
    assert(!dme.first && dme.drops == 2);
    bytes[4] = RELAY_TYPED;
    assert(mp_net_enqueue(PACKET_RELAY, (reader){bytes, DME_PACKET_MAX + 6}));
    assert(dme.drops == 3 && !dme.first);

    for (int kind = 4; kind <= 6; kind++) {
        bytes[4] = (uint8_t)kind;
        assert(mp_net_enqueue(PACKET_RELAY, (reader){bytes, 6}));
        dme_deliver();
    }

    assert(!dme.first && dme.drops == 6);
    room.host = 20;
    const size_t before = srv.out_len;

    for (int kind = 4; kind <= 6; kind++) {
        rac3_mp_net_room_send(0, kind, bytes, 1);
    }

    assert(srv.out_len == before && dme.drops == 9);
    mp_net_party_gone();
}

/* A TLS write can require an identical retry even if no byte was consumed.
 * A newer sample may only replace a frame after the offered record. */
static void retry_write(openrac_transport* stream) {
    setup();
    srv.out_len = srv.partial = 0;
    const uint8_t data[] = {0x80, 2, CHANNEL_PLAYER_STATE_CHANGE, 1};

    rac3_mp_net_room_send(0, RELAY_TYPED, data, sizeof data);
    stream->blocked = 1;
    mp_net_link_flush(&srv);
    const size_t first = srv.out_len;

    assert(first && srv.partial == first);
    rac3_mp_net_room_send(0, RELAY_TYPED, data, sizeof data);
    mp_net_replace_outgoing(0, 0x80, data + 1, sizeof data - 1);
    assert(srv.out_len == first && dme.drops == 1);
    mp_net_replace_outgoing(0, 0x80, data + 1, sizeof data - 1);
    assert(srv.out_len == first && dme.drops == 1);
    stream->blocked = 0;
    mp_net_link_flush(&srv);
    assert(!srv.partial && !srv.out_len);
    mp_net_party_gone();
}

static void backpressure(void) {
    setup();
    uint8_t bytes[104 + 7] = {0, 0, 0, 20, RELAY_ROOM_PACKET, 2, 5};
    reader r = {bytes, sizeof bytes};
    unsigned accepted = 0;

    while (mp_net_enqueue(PACKET_RELAY, r)) {
        assert(++accepted <= DME_QUEUE_BYTES / 104);
    }

    assert(accepted > 64 && dme.queued == accepted && !dme.drops);
    free(take_event(NULL));
    assert(mp_net_enqueue(PACKET_RELAY, r) && dme.queued == accepted && !dme.drops);
    mp_net_party_gone();
}

static void heartbeat(int peer) {
    uint8_t bytes[1024];

    while (recv(peer, bytes, sizeof bytes, MSG_DONTWAIT) > 0) {
    }

    mp_net_heartbeat_start();
    assert(pulse.running);
    PULSE_LOCK();
    pulse.last = mp_net_host_ms() - 3000;
    PULSE_UNLOCK();
    assert(recv(peer, bytes, 13, MSG_WAITALL) == 13);
    const uint8_t time_zero[13] = {0, 0, 0, 9, PACKET_TIME};

    assert(!memcmp(bytes, time_zero, 13));
    pulse_stop();
}

static int voice_setups, voice_ticks;

static void test_voice_setup(const openrac_transport* link, const uint8_t* bytes, size_t length) {
    assert(link == srv.stream && bytes[0] == 1 && length == 81);
    ++voice_setups;
}

static void test_voice_tick(int logging) {
    (void)logging;
    ++voice_ticks;
}

/* The voice list can precede PARTY_INFO. Neither a pending join nor an old room's
 * host can authorize a microphone. The wide table can include characters past slot 7. */
static void voice_scene_test(void) {
    const int32_t old_host = room.host;
    const int old_mode = openrac_online.voice.mode;
    const int old_match = openrac_online.match;
    const int old_loading = room.loading;
    const int old_ready = dme.heroes_ready;

    openrac_online.voice_tick = test_voice_tick;
    voice_tick();
    assert(!openrac_online.voice.admitted);
    room.in = 1;
    room.host = 99;
    voice_tick();
    assert(!openrac_online.voice.admitted);
    room.host = 10;
    voice_tick();
    assert(openrac_online.voice.admitted && !openrac_online.voice.spatial);
    openrac_online.voice.mode = 1;
    openrac_online.match = test_voice = dme.heroes_ready = 1;
    room.loading = 0;
    const gaddr rows = RAC3_LADDR(39, 0x0024DE20u);
    const float eye[] = {1, 2, 3}, left[] = {0, 1, 0}, hero[] = {20, 30, 40};

    memcpy(G(rows - 0x20), eye, sizeof eye);
    memcpy(G(rows + 0x10), left, sizeof left);
    memcpy(G(0x5000A0), hero, sizeof hero);
    voice_tick();
    assert(openrac_online.voice.spatial && openrac_online.voice.heroes[23].valid);
    assert(!openrac_online.voice.heroes[22].valid);
    assert(!memcmp(openrac_online.voice.eye, eye, sizeof eye));
    assert(!memcmp(openrac_online.voice.left, left, sizeof left));
    assert(!memcmp(openrac_online.voice.heroes[23].position, hero, sizeof hero));
    room.loading = 1;
    voice_tick();
    assert(!openrac_online.voice.spatial && voice_ticks == 5);
    test_voice = room.in = 0;
    room.host = old_host;
    room.loading = old_loading;
    dme.heroes_ready = old_ready;
    openrac_online.voice.mode = old_mode;
    openrac_online.match = old_match;
    openrac_online.voice_tick = NULL;
}

/* One local hero and a remote split pair. Exercise the real packet reader,
 * roster replacement, independent mutes and the complete TCP request. */
static void ping_test(uint8_t* party, size_t size) {
    const int old_overlay = overlay, old_ready = dme.heroes_ready;
    const int old_in = room.in, old_started = room.started, old_host = room.host;
    const int old_count = GREF(int, NET_BLOCK + 12);
    const size_t end = srv.out_len;
    const int login = srv.login;

    srv.login = LOGIN_READY;
    overlay = 41;
    room.host = 10;
    room.started = dme.heroes_ready = room.in = 1;
    GREF(int, NET_BLOCK + 12) = 1;
    assert(PACKET_PING == 24 && EXT_PING == 8);
    uint8_t gen[] = {0, 0, 0, 9, 41};
    reader announcement = {gen, sizeof gen};

    on_frame(PACKET_PING, &announcement);
    mp_ping_tick();
    assert(openrac_online.ping.players == 1);
    uint8_t packet[] = {0, 0, 0, 20, 0, 0, 0, 9, 33, 11, 0, 0, 0x80, 0, 1, 2};
    reader add = {packet, sizeof packet};
    PingMarker* remote = &pings.live[4 * PING_LIMIT];

    for (size_t n = 0; n < sizeof packet; ++n) {
        if (n != 5) {
            mp_ping_receive((reader){packet, n});
        }
    }

    assert(!remote->id);
    packet[13] = 1; /* 1024 plus one quantum */
    mp_ping_receive(add);
    packet[13] = 0;
    packet[7] = 8;
    mp_ping_receive(add);
    packet[7] = 9;
    assert(!remote->id);
    on_frame(PACKET_PING, &add);
    assert(remote->id == 33 && remote->kind == 3 && remote->point.xyz[1] == 32768);
    const int64_t expires = remote->expires;

    mp_ping_receive(add);
    assert(remote->expires == expires && !remote[1].id);
    ping_expire(expires - 1);
    assert(remote->id);
    ping_expire(expires);
    assert(!remote->id);
    mp_ping_receive(add);
    const int text = openrac_online.members[1].muted;

    openrac_online.mute_ping(20, 1);
    assert(!remote->id && openrac_online.members[1].muted == text);
    mp_ping_receive(add);
    assert(!remote->id);
    packet[9] = 3;
    mp_ping_receive(add);
    assert(pings.live[2 * PING_LIMIT].id == 33);
    openrac_online.mute_ping(20, 1);
    packet[9] = 11;
    mp_ping_receive(add);
    assert(remote->id == 33);
    packet[9] |= PING_CANCEL;
    mp_ping_receive(add);
    assert(!remote->id && pings.live[2 * PING_LIMIT].id == 33);

    const PingPoint point = {{0, 32768, 258}};

    ping_send(0, 0, 3, point);
    const uint8_t request[] = {0, 0, 0, 13, 24, 0, 0, 0, 9, 1, 3, 0, 0, 0x80, 0, 1, 2};

    assert(srv.out_len == end + sizeof request && !memcmp(srv.out + end, request, sizeof request));
    assert(!pings.live[0].id);
    packet[3] = 10;
    packet[8] = 1;
    packet[9] = 3;
    mp_ping_receive(add);
    assert(pings.live[0].id == 1);
    ping_send(0, 0, 1, (PingPoint){{32, 32768, 258}});
    assert(srv.out[srv.out_len - 8] == 1 && srv.out[srv.out_len - 7] == (3 | PING_CANCEL));
    assert(!same_spot(point, (PingPoint){{33, 32768, 258}}));
    assert(!same_spot(point, (PingPoint){{32768, 0, 32768}}));

    /* A team switch retires the old generation and any held wheel. */
    openrac_online.ping.selection[0] = 2;
    party[size - 1] = 0;
    assert(read_roster((reader){party, size}));
    assert(!pings.generation && !pings.live[0].id && !openrac_online.ping.selection[0]);
    party[size - 1] = 1;
    assert(read_roster((reader){party, size}));
    mp_ping_receive(announcement);
    GREF(int, NET_BLOCK + 12) = 2;
    mp_ping_tick();
    assert(!openrac_online.ping.players);
    openrac_online.seats[1] = (struct openrac_online_seat){10, 1, 0};
    mp_ping_tick();
    assert(!openrac_online.ping.players);
    openrac_online.seats[1].team = 1;
    overlay = 51;
    mp_ping_tick();
    assert(openrac_online.ping.players == 3);
    ping_send(1, 1, 2, point);
    assert(srv.out[srv.out_len - 7] == 10);
    mp_ping_receive(add);
    assert(pings.live[0].id == 1);
    overlay = 52;
    mp_ping_tick();
    assert(!pings.generation && !openrac_online.ping.players && !pings.live[0].id);
    overlay = 41;
    mp_ping_receive(announcement);
    gen[3] = gen[4] = 0; /* FFA or match end */
    mp_ping_receive(announcement);
    mp_ping_tick();
    assert(!pings.generation && !openrac_online.ping.players);
    openrac_online.seats[1] = roster.seats[1];
    GREF(int, NET_BLOCK + 12) = old_count;
    room.host = old_host;
    room.in = old_in;
    room.started = old_started;
    dme.heroes_ready = old_ready;
    overlay = old_overlay;
    srv.out_len = end;
    srv.login = login;
}

/* A real encoded game offer, two sessions and a public message whose first
 * byte a type-1 callback would interpret as a lobby command. */
static void chat_test(void) {
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.session = 10;
    srv.login = LOGIN_OFFER;
    srv.state = 1;
    assert(CLIENT_POLICY == 32 && CLIENT_CHAT == 64 && PACKET_STATUS == 16);
    assert(PACKET_CHAT2 == 17 && PACKET_CARD == 18 && PACKET_ROSTER == 19);
    const uint8_t offer_bytes[22] = {[21] = 1};
    reader offer_body = {offer_bytes, sizeof offer_bytes};

    login_offer(&srv, &offer_body);
    assert(srv.chat && openrac_online.active && srv.out[4] == PACKET_CARD);
    assert(CLIENT_EXTENDED == 128 && PACKET_SECURE_UDP == 20 && PACKET_VOICE_ROSTER == 21);
    assert(EXT_RELAY_STATE == 4 && PACKET_RELAY_STATE == 22 && PACKET_STATE_GENERATION == 23);
    openrac_online.voice_setup = test_voice_setup;
    uint8_t keys[81] = {1, [4] = 7};

    state_word(keys + 5, (uint32_t)srv.session);
    reader setup = {keys, sizeof keys};

    stream.plain = 1;
    on_frame(PACKET_SECURE_UDP, &setup);
    assert(!voice_setups && !srv.state_relay);
    stream.plain = 0;
    on_frame(PACKET_SECURE_UDP, &setup);
    assert(voice_setups == 1 && srv.state_relay);
    openrac_online.voice_setup = NULL;
    keys[4] = 5;
    on_frame(PACKET_SECURE_UDP, &setup);
    assert(srv.state_relay);
    keys[8] ^= 1;
    on_frame(PACKET_SECURE_UDP, &setup);
    assert(!srv.state_relay);
    keys[8] ^= 1;
    keys[4] = 3;
    on_frame(PACKET_SECURE_UDP, &setup);
    assert(!srv.state_relay);
    lobby.connected = 1;
    lobby_queued = 0;
    const uint8_t list[] = {0,   0,   0, 0, 2, 0,   0, 0, 10, 0, 1,   'A', 0, 0,   0,
                            0,   0,   0, 0, 0, 255, 1, 0, 0,  0, 20,  0,   4, 'S', 'h',
                            'i', 't', 0, 0, 0, 0,   0, 0, 0,  8, 255, 0,   0};

    for (size_t cut = 0; cut < sizeof list; cut++) {
        assert(!read_roster((reader){list, cut}));
    }

    assert(read_roster((reader){list, sizeof list}));
    assert(openrac_online.count == 2 && !strcmp(openrac_online.members[1].name, "****"));
    uint8_t message[] = {0, 0, 0, 20, 0, 0, 0, 0, 0, 1, 'N', '0', '0', '0', '0', 1, 12, 'R'};

    mp_chat_receive(PACKET_CHAT2, (reader){message, sizeof message});
    assert(lobby_queued == 1 && lobby_queue[0].len == 130);
    const uint8_t* lobby_notice = lobby_queue[0].bytes;

    assert(lobby_notice[0] == 1 && lobby_notice[1] == 0x3c && !get32(lobby_notice + 2 + 0x3c));
    assert(!strcmp((const char*)lobby_notice + 2 + 0x40, "N0000R"));
    mp_chat_receive(PACKET_CHAT2, (reader){message, sizeof message});
    assert(lobby_queued == 1);
    message[9] = 2;
    message[3] = 21;
    mp_chat_receive(PACKET_CHAT2, (reader){message, sizeof message});
    message[3] = 20;
    openrac_online.mute(20);
    mp_chat_receive(PACKET_CHAT2, (reader){message, sizeof message});
    assert(lobby_queued == 1);
    openrac_online.mute(20);

    for (int i = 0; i < 70; i++) {
        message[9] = (uint8_t)(i + 2);
        mp_chat_receive(PACKET_CHAT2, (reader){message, sizeof message});
    }

    assert(lobby_queued == 16 && openrac_online.lines == 64);
    uint8_t req[0x70] = {0};

    memset(req + 0x2c, 'a', 63);
    mp_net_lobby_request(1, 0x98, req, 0x6c);
    assert(get32(lobby_queue[16].bytes + 2 + M_STATUS) == -0x3c7);
    req[0x2c + 62] = 0;
    mp_net_lobby_request(1, 0x98, req, 0x6c);
    assert(get32(lobby_queue[17].bytes + 2 + M_STATUS) == M_SUCCESS);
    mp_net_lobby_dispatch(0x31000);
    assert(dispatches == 18 && lobby_queued == 1);
    mp_net_lobby_dispatch(0x31000);
    assert(dispatches == 19 && !lobby_queued);
    mp_net_lobby_request(1, 0xdc, req, 0x1c);
    assert(lobby_queued == 2 && !get32(lobby_queue[0].bytes + 2 + 0xcc));
    assert(get32(lobby_queue[1].bytes + 2 + 0xcc) == 1);
    assert(!strcmp((const char*)lobby_queue[1].bytes + 2 + 0x20, "****"));
    lobby_queued = 0;
    mp_net_lobby_request(1, 0x35, req, 0x64);
    assert(get32(lobby_queue[0].bytes + 2 + 0x5c) == 2);
    assert(get32(lobby_queue[0].bytes + 2 + 0x60) == 32);
    lobby_queued = 0;
    const uint8_t visible[] = {0,   0, 0, 20,  2, 3, 0xff, 0xff, 5,   0,   1,
                               '1', 0, 1, '2', 0, 0, 4,    'n',  'o', 'n', 'e'};
    mp_chat_receive(PACKET_CARD, (reader){visible, sizeof visible});
    assert(openrac_online.members[1].card.input == 5);
    /* No malformed public update may replace a card or leave a partial identity. */
    const uint8_t invalid[][2] = {{4, 3}, {5, 5}, {8, 6}, {11, 31}, {15, 2}, {21, 's'}};

    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        uint8_t body[sizeof visible];

        memcpy(body, visible, sizeof visible);
        body[invalid[i][0]] = invalid[i][1];
        reader update = {body + 4, sizeof body - 4};
        chat_card bad;

        assert(!read_card(&update, &bad));
        mp_chat_receive(PACKET_CARD, (reader){body, sizeof body});
        assert(!memcmp(openrac_online.members[1].card.build, "2", 2));
        assert(openrac_online.members[1].card.input == 5);
    }

    assert(openrac_online.lines > 0);
    chat_line* previous_line = &openrac_online.history[openrac_online.lines - 1];

    previous_line->sender = 20;
    previous_line->card = openrac_online.members[1].card;
    const uint8_t hidden[] = {0, 0, 0, 20, 1};

    mp_chat_receive(PACKET_CARD, (reader){hidden, sizeof hidden});
    assert(
        openrac_online.members[1].card.visibility == 1 && !openrac_online.members[1].card.build[0]
    );
    assert(previous_line->card.visibility == 1 && !previous_line->card.version[0]);
    mp_chat_receive(PACKET_CARD, (reader){visible, sizeof visible});
    previous_line->card = openrac_online.members[1].card;
    assert(read_roster((reader){list, sizeof list}));
    assert(!previous_line->card.visibility && !previous_line->card.build[0]);
    srv.out_len = 0;
    put32(req + 0x28, 1);
    put32(req + 0x2c, -1);
    mp_net_lobby_request(1, 0x3b, req, sizeof req);
    assert(!srv.out_len);
    put32(req + 0x28, 0);
    mp_net_lobby_request(1, 0x3b, req, sizeof req);
    assert(srv.out[4] == PACKET_CHAT2 && srv.out[5] == CHAT_LOBBY && !srv.out[6]);
    const size_t end = srv.out_len;
    uint8_t check[0x6c] = {0};

    memcpy(check + 0x2c, req + 0x30, 64);
    mp_net_lobby_request(1, 0x98, check, sizeof check);
    assert(get32(lobby_queue[0].bytes + 2 + M_STATUS) == M_SUCCESS);
    assert(sending.cursor == 1);
    lobby_queued = 0;
    mp_net_lobby_request(1, 0x3b, req, sizeof req);
    assert(srv.out_len == end);
    /* Quick-only mode sends the lobby set's English presets. A custom line has the text tag. */
    strcpy(openrac_online.hud.phrases[6], "Go west");
    assert(chat_send(0, 6, NULL));
    assert(srv.out[end + 5] == CHAT_LOBBY && !srv.out[end + 6]);
    assert(!memcmp(srv.out + end + 11, "Go west", 7));
    const size_t custom_end = srv.out_len;

    test_quick = 1;
    assert(!chat_send(0, -1, "manual") && srv.out_len == custom_end);
    /* The lobby's slot 6 is "On my way", phrase 7, which still travels as a quick id. */
    assert(chat_send(0, 6, NULL) && srv.out[custom_end + 6] == 1 && srv.out[custom_end + 11] == 7);
    /* Its slot 0 is "Good luck, have fun", phrase 8, which travels as its English text. */
    const size_t preset = srv.out_len;
    /* Three lines spent the rate limit's credit; 4500 ms of it is room for three more. */
    sending.credit = 4500;
    assert(chat_send(0, 0, NULL) && !srv.out[preset + 6]);
    assert(!memcmp(srv.out + preset + 11, "Good luck, have fun", 19));
    test_quick = 0;
    srv.out_len = end;
    openrac_online.mute(20);
    const int mask = quiet_mask;

    assert(read_roster((reader){list, sizeof list}));
    assert(quiet_mask == mask && openrac_online.members[1].muted == (mask & 1));
    openrac_online.mute(20);
    /* Only a complete roster for a single side can deliver the team channel. */
    uint8_t party[] = {0, 0,  0, 10, 2,  0, 0, 0,   10, 0, 1, 'A', 0, 0, 0, 0,  0, 0, 0, 0, 0,
                       1, 0,  0, 0,  20, 0, 1, 'B', 0,  0, 0, 0,   0, 0, 0, 8,  1, 1, 3, 0, 0,
                       0, 10, 0, 0,  1,  0, 0, 0,   20, 0, 2, 1,   0, 0, 0, 20, 1, 4, 1};
    assert(read_roster((reader){party, sizeof party}));
    assert(openrac_online.seats[4].local == 1 && openrac_online.seats[4].session == 20);
    ping_test(party, sizeof party);
    const int previous_room = room.in;

    room.in = 0; /* PARTY_INFO can still be queued. */
    uint8_t voice[] = {0, 0, 0, 1, 2, 2, 0, 0, 0, 10, 1, 0, 0, 0, 20, 1};

    mp_chat_receive(PACKET_VOICE_ROSTER, (reader){voice, sizeof voice});
    assert(openrac_online.voice.revision == 1 && openrac_online.members[1].voice == 2);
    voice_scene_test();
    voice[14] = 10;
    mp_chat_receive(PACKET_VOICE_ROSTER, (reader){voice, sizeof voice});
    assert(!openrac_online.voice.revision);
    room.in = previous_room;
    /* A quick id reads in English in every language. */
    const uint8_t quick[] = {2, 1, 0, 0, 0, 1, 4};

    openrac_game_language = 2;
    assert(read_line(PACKET_CHAT2, (reader){quick, sizeof quick}, 20));
    assert(!strcmp(openrac_online.history[openrac_online.lines - 1].text, "Thanks"));
    assert(!lobby_queued);
    party[sizeof party - 1] = 0;
    assert(read_roster((reader){party, sizeof party}));
    assert(sender_of(20)->team == -1);
    const uint8_t next[] = {2, 1, 0, 0, 0, 2, 4};

    assert(!read_line(PACKET_CHAT2, (reader){next, sizeof next}, 20));
    party[sizeof party - 2] = 2;
    assert(!read_roster((reader){party, sizeof party}));
    assert(openrac_online.seats[4].session == 20);
    openrac_game_language = 1;
    openrac_online.input = 4;
    mp_chat_tick();
    assert(srv.out_len == end);
    sending.card_at -= 2100;
    mp_chat_tick();
    assert(srv.out_len > end && srv.out[end + 4] == PACKET_CARD);
    const size_t updated = srv.out_len;

    sending.card_at -= 2100;
    mp_chat_tick();
    assert(srv.out_len == updated);
    memset(&sending, 0, sizeof sending);
    assert(spend(10000, "one", -1) && spend(10000, "two", -1) && spend(10000, "three", -1));
    assert(!spend(11499, "four", -1) && spend(11500, "four", -1));
    assert(!spend(19999, "one", -1) && spend(20000, "one", -1));
    srv.chat = 0;
    room.in = 1;
    room.host = 10;
    room.count = 2;
    room.m[0].id = 10;
    room.m[1].id = 20;
    strcpy(room.m[1].name, "Guest");
    openrac_online.staging = 1;
    mp_chat_close();
    mp_chat_open();
    assert(!openrac_online.staging);
    assert(!openrac_online.extended && openrac_online.count == 2);
    const uint8_t old[] = {0, 2, 'o', 'k'};

    assert(read_line(PACKET_CHAT, (reader){old, sizeof old}, 20));
    openrac_online.mute(20);
    assert(!read_line(PACKET_CHAT, (reader){old, sizeof old}, 20));
    assert(!chat_send(1, -1, "private") && !chat_send(0, 7, NULL));
    assert(chat_send(0, -1, "text") && srv.out[updated + 4] == PACKET_CHAT);
    memset(&room, 0, sizeof room);
    /* A card refusal reaches the same notice after the server has accepted HELLO. */
    assert(srv.login == LOGIN_READY);
    const uint8_t mods[] = {ERROR_MODS};
    reader refusal_body = {mods, sizeof mods};

    on_frame(PACKET_ERROR, &refusal_body);
    assert(!srv.stream && !strcmp(srv.refusal, "Please turn off mods and try again."));
    assert(!openrac_online.active && !openrac_online.count && openrac_online.lines);
    mp_chat_logout();
    assert(!openrac_online.lines);
    lobby_queued = 0;
    lobby.connected = 0;
    memset(&srv, 0, sizeof srv);
}

static reader filter_request(int op) {
    reader r = {srv.out, srv.out_len};
    const int length = mp_net_rd_i32(&r);

    assert((size_t)length == r.n && mp_net_rd_u8(&r) == PACKET_PARTY);
    assert(mp_net_rd_u8(&r) == op);

    if (op != PARTY_ACTION) {
        assert(mp_net_rd_u8(&r) == MP_POLICY_VERSION);
    }

    srv.out_len = 0;

    return r;
}

/* Trusted-only creation: the flag only on a negotiated TLS link, never a v1 fallback, and the
 * server's FILTERED refusal in the game's own words. */
static void trusted_rooms(void) {
    char text[65];
    uint8_t create[0xD4] = {0};

    put32(create + 0x30, 8);
    memcpy(create + 0x38, "Trusted", 8);
    openrac_online.filters.trusted = 1;
    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    assert(lobby.create_waiting && lobby.create_trusted);
    reader r = filter_request(PARTY_CREATE2);

    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, NET_FAMILY) && mp_net_rd_u8(&r) == 1 && mp_net_rd_u8(&r) == 8);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "Trusted") && (mp_net_rd_u8(&r) & ~MP_VOICE) == MP_TRUSTED);
    notice[0] = 0;
    dialog = 0;
    /* Missing the check has a different fix from mismatched data. */
    const char required[] = "This server needs the game data check.";
    uint8_t body[3 + sizeof required - 1] = {ERROR_GAME_DATA, 0, sizeof required - 1};

    memcpy(body + 3, required, sizeof required - 1);
    r = (reader){body, sizeof body};
    on_frame(PACKET_ERROR, &r);
    assert(!strcmp(notice, required));

    const uint8_t filtered[] = {ERROR_FILTERED};

    r = (reader){filtered, sizeof filtered};
    on_frame(PACKET_ERROR, &r);
    assert(dialog == 0x2A && strstr(notice, "trusted player score") && !lobby.create_waiting);
    lobby_queued = 0;

    /* Without TLS policy negotiation a trusted-only game is refused locally, never created open. */
    srv.stream->plain = 1;
    srv.out_len = 0;
    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    assert(!srv.out_len && !lobby.create_waiting && lobby_queued == 1);
    assert(get32(lobby_queue[0].bytes + 2 + M_STATUS) == -987);
    lobby_queued = 0;
    srv.stream->plain = 0;
    openrac_online.filters.trusted = 0;
}

/* An invitation opened in the launcher: the endpoint first, then the code; JOIN2 route 2. */
static void invitations(void) {
    net_login.direct = 1;
    snprintf(net_login.host, sizeof net_login.host, "play.test");
    snprintf(net_login.port, sizeof net_login.port, "7770");
    assert(lobby.games_count == 1 && !strcmp(lobby.games[0].code, "ABCDEF"));
    const int32_t world = lobby.games[0].world;

    assert(mp_filters_code_world("abcdef") == world && mp_filters_code_world("ABCDEG") == -1);

    char hex[400], text[65];
    assert(server_endpoint(hex, sizeof hex) && !strcmp(hex, "706c61792e746573743a37373730"));

    for (int pass = 0; pass < 2; pass++) {
        social_answer = pass ? "1" : "0";
        uint8_t join[0xC4] = {0};

        put32(join + 0x28, world);
        mp_net_lobby_request(1, 0xF3, join, sizeof join);
        assert(!strcmp(social_command, "invited ABCDEF 706c61792e746573743a37373730"));
        reader r = filter_request(PARTY_JOIN2);

        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, NET_FAMILY) && mp_net_rd_u8(&r) == 1 && mp_net_rd_u8(&r) == 2 * pass);
        mp_net_rd_text(&r, text, sizeof text);
        assert(!strcmp(text, "ABCDEF") && mp_net_rd_i32(&r) == 99);
        mp_net_rd_text(&r, text, sizeof text);
        assert(!text[0] && !r.n);
        lobby.join_waiting = 0;
    }

    /* An IPv6 literal is bracketed, as the invitation names it. */
    snprintf(net_login.host, sizeof net_login.host, "::1");
    assert(server_endpoint(hex, sizeof hex) && !strcmp(hex, "5b3a3a315d3a37373730"));

    /* Where the launcher was asked to go, asked again only after a few seconds. */
    social_answer = "1798000000 [::1]:7770 ABCDEF";
    const mp_opened* opened = mp_filters_invitation();

    assert(!strcmp(social_command, "invitation") && opened->serial == 1798000000);
    assert(!strcmp(opened->address, "[::1]:7770") && !strcmp(opened->code, "ABCDEF"));
    social_answer = NULL;
    social_command[0] = 0;
    assert(mp_filters_invitation()->serial == 1798000000 && !social_command[0]);

    mp_opened read;

    assert(read_opened("7 play.example.org:7770", &read) && !read.code[0]);
    static const char* const UNREAD[] = {
        "",
        "7",
        "0 a:1",
        "x a:1",
        "7 a:1 ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567",
        "7 a:1 abc/ef",
    };

    for (size_t i = 0; i < sizeof UNREAD / sizeof UNREAD[0]; i++) {
        assert(!read_opened(UNREAD[i], &read));
    }

    social_answer = NULL;
    net_login.direct = 0;
    net_login.host[0] = net_login.port[0] = 0;
}

static void policy_packets(void) {
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.filters = 1;
    srv.login = LOGIN_READY;
    srv.session = 10;
    char text[65];

    /* The policy suffix follows a legacy listing, including its opaque advert. */
    uint8_t listing[] = {1,   1, 0,  6,   'A', 'B', 'C', 'D', 'E', 'F', 0, 1,
                         'H', 2, 4,  255, 255, 0,   0,   0,   0,   0,   5, MP_VOICE,
                         0,   1, 31, 63,  0,   10,  0,   30,  255, 255};

    for (size_t n = 0; n < sizeof listing; ++n) {
        assert(!mp_filters_validate((reader){listing, n}));
    }

    assert(mp_filters_validate((reader){listing, sizeof listing}));
    listing[4] = '\n';
    assert(!mp_filters_validate((reader){listing, sizeof listing}));
    listing[4] = 'A';
    listing[25] = 3;
    assert(!mp_filters_validate((reader){listing, sizeof listing}));

    /* The three native forms have different offsets, including a nonempty
     * spectator password immediately following the CREATE field. */
    uint8_t create[0xD4] = {0};

    put32(create + 0x30, 8);
    memcpy(create + 0x38, "Test", 5);
    memcpy(create + 0x78, "secret", 7);
    memcpy(create + 0x98, "private", 8);
    GREF(uint8_t, NET_BLOCK + 0xAA) = 1;
    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    GREF(uint8_t, NET_BLOCK + 0xAA) = 0;
    assert(lobby.create_waiting && !lobby.create_req[0x98]);
    lobby.create_waiting = lobby.create_echo = 0;
    reader r = filter_request(PARTY_CREATE2);

    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, NET_FAMILY) && mp_net_rd_u8(&r) == 2 && mp_net_rd_u8(&r) == 8);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "Test") && !(mp_net_rd_u8(&r) & ~MP_VOICE));
    assert(mp_net_rd_u8(&r) == 31 && mp_net_rd_u8(&r) == 63 && !mp_net_rd_u16(&r));
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "secret") && !r.n && !lobby.create_req[0x78]);

    /* The advertised eight seats cannot override the server's effective four.
     * The Medius GameList and WorldSecurity replies must agree about the lock. */
    uint8_t rows[1 + sizeof listing + ADVERT_BASE] = {PARTY_LIST2};

    listing[17] = ADVERT_BASE >> 8;
    listing[18] = ADVERT_BASE & 255;
    listing[22] = 99;
    listing[23] = MP_LOCKED | MP_VOICE;
    listing[25] = 1;
    memcpy(rows + 1, listing, 19);
    rows[20] = ADVERT_VERSION;
    put32(rows + 20 + 5, 8);
    put32(rows + 20 + 29, 1 << 3);
    memcpy(rows + 20 + ADVERT_BASE, listing + 19, sizeof listing - 19);
    lobby.list_waiting = 1;
    r = (reader){rows, sizeof rows};
    mp_net_on_party(&r);
    assert(lobby.games_count == 1 && lobby_queued == 1 && !lobby.list_waiting);
    const uint8_t* game = lobby_queue[0].bytes + 2;

    assert(get32(game + 0x40) == 1 && game[0x24] == 4);
    assert(lobby.games[0].policy.latency_ms == 30 && lobby.games[0].policy.map == 40);
    const int32_t world = get32(game + M_BODY);

    lobby_queued = 0;
    r = (reader){rows, sizeof rows - 1};
    mp_net_on_party(&r);
    assert(lobby.games_count == 1 && lobby.games[0].world == world);
    openrac_online.filters.available = 1;
    assert(!mp_filters_show(&lobby.games[0].policy, 4));
    openrac_online.filters.available = 0;
    uint8_t join[0xC4] = {0};

    put32(join + 0x28, world);
    mp_net_lobby_request(1, 0x88, join, 0x30);
    assert(lobby_queued == 1 && get32(lobby_queue[0].bytes + 2 + 0x24) == 1);
    lobby_queued = 0;
    memcpy(join + 0x30, "secret", 7);
    mp_net_lobby_request(1, 0xF3, join, sizeof join);
    assert(lobby.join_waiting);
    r = filter_request(PARTY_JOIN2);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, NET_FAMILY) && mp_net_rd_u8(&r) == 1 && !mp_net_rd_u8(&r));
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "ABCDEF") && mp_net_rd_i32(&r) == 99);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "secret") && !r.n && !lobby.join_req[0x30]);

    uint8_t challenge[24] = {[16] = 255, [23] = 7};

    mp_filters_packet(PARTY_RESERVED, (reader){challenge + 16, 8});
    r = filter_request(PARTY_RESERVED);
    assert(r.n == 8 && !memcmp(r.p, challenge + 16, 8));
    const int reasons[] =
        {ERROR_MATCH_STARTED,
         ERROR_PARTY_FULL,
         ERROR_FILTERED,
         ERROR_ROOM_PASSWORD,
         ERROR_POLICY_CHANGED,
         ERROR_TRY_LATER,
         ERROR_SECURE_ONLY};
    const int boxes[] = {0x31, 0x32, 0x33, 0x0A, 0x28, 1, 1};

    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        refusal(&srv, reasons[i], &r);
        assert(dialog == boxes[i]);
    }

    lobby.join_waiting = 0;
    mp_filters_packet(PARTY_RESERVED, (reader){challenge + 16, 8});
    assert(!srv.out_len);
    r = (reader){challenge, sizeof challenge};
    on_frame(PACKET_TIME, &r);
    r = (reader){srv.out, srv.out_len};
    assert(mp_net_rd_i32(&r) == 17 && mp_net_rd_u8(&r) == PACKET_TIME);
    assert(read_time(&r) == UINT64_MAX && r.n == 8 && !memcmp(r.p, challenge + 16, 8));
    srv.out_len = 0;

    /* A complete TIME suffix replaces all samples at once, including expired measurements. */
    uint8_t samples[] = {2, 0, 0, 0, 10, 0, 52, 0, 0, 0, 20, 255, 255};

    openrac_online.count = 2;
    openrac_online.members[0].session = 20;
    openrac_online.members[1].session = 10;
    openrac_online.members[1].ping_ms_plus_one = 81;

    for (size_t n = 0; n < sizeof samples; ++n) {
        assert(!mp_score_pings((reader){samples, n}));
        assert(openrac_online.members[1].ping_ms_plus_one == 81);
    }

    const uint8_t empty[] = {0};

    assert(!mp_score_pings((reader){empty, sizeof empty}));
    samples[10] = 10;
    assert(!mp_score_pings((reader){samples, sizeof samples}));
    samples[10] = 20;
    samples[11] = 128;
    assert(!mp_score_pings((reader){samples, sizeof samples}));
    samples[11] = 255;
    uint8_t extended[24 + sizeof samples];

    memcpy(extended, challenge, 24);
    memcpy(extended + 24, samples, sizeof samples);
    r = (reader){extended, sizeof extended};
    on_frame(PACKET_TIME, &r);
    assert(openrac_online.members[0].ping_ms_plus_one == 0);
    assert(openrac_online.members[1].ping_ms_plus_one == 53);
    assert(srv.out_len == 21);
    srv.out_len = 0;
    openrac_online.count = 0;

    srv.locked = 1;
    const unsigned token = mp_filters_keyboard_begin();

    assert(token && !mp_filters_prompt());
    mp_filters_reset();
    mp_filters_keyboard_end(token, "old-city");
    assert(!srv.out_len);
    srv.unlocking = 0;
    uint8_t channel[0x4C] = {"ChannelRequest"};

    memcpy(channel + 0x2C, "city", 5);
    mp_net_lobby_request(1, 0x25, channel, sizeof channel);
    assert(!lobby_queued && lobby.channel_waiting);
    r = filter_request(PARTY_CHANNEL2);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "city") && !r.n && !lobby.channel_req[0x2C]);
    mp_filters_packet(PARTY_CHANNEL2, (reader){challenge, 1});
    assert(!srv.locked && !srv.unlocking && !lobby.channel_waiting && lobby_queued == 1);
    const uint8_t* answer = lobby_queue[0].bytes + 2;

    assert(!memcmp(answer, channel, 21) && get32(answer + M_STATUS) == M_SUCCESS);
    assert(get32(answer + M_BODY + 0x34) == M_WORLD_LOBBY);
    lobby_queued = 0;

    /* Only a receipt paired with a line actually delivered to this viewer is sent. */
    uint8_t roles[] = {1, 0, 0, 0, 20, 0, 64, 255, 255};
    uint8_t proof[48] = {[3] = 20, [7] = 7, [8] = 42, [47] = 3};

    mp_filters_packet(PARTY_ROLES, (reader){roles, sizeof roles});
    assert(!mp_filters_action(20, ACTION_KICK));

    for (int pass = 0; pass < 3; ++pass) {
        if (pass < 2) {
            mp_filters_packet(PARTY_EVIDENCE, (reader){proof, sizeof proof});
            mp_filters_delivered(20, pass ? 7 : 6);
        } else {
            displayed[0].received -= 120000;
        }

        assert(mp_filters_action(20, ACTION_REPORT));
        r = filter_request(PARTY_ACTION);
        assert(mp_net_rd_u8(&r) == ACTION_REPORT && mp_net_rd_i32(&r) == 20);
        assert(mp_net_rd_i32(&r) > 0);
        mp_net_rd_text(&r, text, sizeof text);
        assert(mp_net_rd_u8(&r) == (pass == 1));
        assert(pass == 1 ? r.n == 40 && !memcmp(r.p, proof + 8, 40) : !r.n);
    }

    openrac_online.filters.selected = 20;
    openrac_online.filters.action = ACTION_REPORT;
    roles[6] = 0;
    mp_filters_packet(PARTY_ROLES, (reader){roles, sizeof roles});
    assert(!openrac_online.filters.selected && openrac_online.filters.action == -1);
    roles[6] = 64;
    mp_filters_packet(PARTY_ROLES, (reader){roles, sizeof roles});
    uint8_t accepted[] = {PARTY_RECEIPT, ACTION_REPORT, 1};

    r = (reader){accepted, sizeof accepted};
    mp_net_on_party(&r);
    assert(dialog == 0x1720);
    accepted[2] = 0;
    r = (reader){accepted, sizeof accepted};
    mp_net_on_party(&r);
    assert(dialog == 1);
    trusted_rooms();
    invitations();
    /* A local block hides a host immediately. Only a signed key is eligible. */
    uint8_t owner[9 + 64] = {1, 0, 0, 0, 20, 0, 1, 0, 64};

    memset(owner + 9, 'a', 64);
    mp_filters_packet(PARTY_ROLES, (reader){owner, sizeof owner});
    mp_listing local = lobby.games[0].policy;

    memset(local.host_key, 'a', 64);
    social_answer = local.host_key;
    mp_filters_refresh_blocks();
    assert(mp_filters_blocked(20) && !mp_filters_blocked(21) && !mp_filters_show(&local, 4));
    social_answer = "";
    mp_filters_refresh_blocks();
    assert(!mp_filters_blocked(20) && mp_filters_show(&local, 4));
    social_answer = NULL;
    assert(mp_filters_action(20, ACTION_BLOCK) && !mp_filters_show(&local, 4));
    assert(mp_filters_action(20, ACTION_BLOCK) && mp_filters_show(&local, 4));
    /* Restoring a portable block hides the listing and sends one private key in CREATE2. */
    social_answer = "4 1 "
                    "02030303030303030303030303030303030303030303030303030303030303030301004e0000"
                    "0000000000000000000000000000000000000000000000000000000000000000000000000001"
                    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa010058000000"
                    "00000000000000";
    assert(openrac_social_refresh() && !mp_filters_show(&local, 4));
    assert(openrac_social_blocked(openrac_social_key(20)));
    assert(toggle_key(blocks, &nblocks, local.host_key));
    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    r = filter_request(PARTY_CREATE2);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, NET_FAMILY));
    mp_net_rd_u16(&r);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "Test"));
    mp_net_rd_u8(&r);
    mp_net_rd_u16(&r);
    assert(mp_net_rd_u8(&r) == 1);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, local.host_key) && mp_net_rd_u8(&r) == 0);
    mp_net_rd_text(&r, text, sizeof text);
    assert(!r.n);
    assert(toggle_key(blocks, &nblocks, local.host_key));
    lobby.create_waiting = lobby.create_echo = 0;
    openrac_social_clear();
    social_answer = NULL;
    assert(!srv.out_len);
    stream.plain = 1;
    assert(!mp_filters_action(20, ACTION_KICK));
    mp_net_lobby_request(1, 0x25, channel, sizeof channel);
    mp_net_lobby_request(1, 0xF3, join, sizeof join);
    mp_net_lobby_request(1, 0xF4, create, sizeof create);
    assert(!srv.out_len && lobby_queued == 3);
    assert(get32(lobby_queue[0].bytes + 2 + M_STATUS) == M_INVALID_PASSWORD);
    assert(get32(lobby_queue[1].bytes + 2 + M_STATUS) == M_INVALID_PASSWORD);
    assert(get32(lobby_queue[2].bytes + 2 + M_STATUS) == -987);
    lobby_queued = 0;
    mp_filters_logout();
    memset(&lobby, 0, sizeof lobby);
    memset(&srv, 0, sizeof srv);
}

/* A NOTICE's text alone, or, on a link with OFFER_NOTICES, its kind and server action. */
static void notices(void) {
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.login = LOGIN_READY;
    srv.session = 10;
    uint8_t frame[1100];

    const struct {
        const char* trailer;
        size_t trailer_bytes;
        int negotiated, kind;
        const char* action;
    } cases[] = {
        {"", 0, 1, NOTICE_INFO, ""},
        {"\x02\x00\x0cserver:rules", 15, 1, NOTICE_MAINTENANCE, "rules"},
        {"\x01\xff\xff", 3, 1, NOTICE_WARNING, ""},
        {"\x00\x00\x00", 3, 1, NOTICE_INFO, ""},
        {"\x02\x00\x0cclient:rules", 15, 1, NOTICE_INFO, ""},  /* not a server action */
        {"\x03\xff\xff", 3, 1, NOTICE_INFO, ""},               /* no such kind */
        {"\x01\x00\x08server:R", 11, 1, NOTICE_INFO, ""},      /* key out of [a-z0-9_] */
        {"\x01\x00\x07server:", 10, 1, NOTICE_INFO, ""},       /* empty key */
        {"\x01\x00\x0dserver:rules", 15, 1, NOTICE_INFO, ""},  /* length past the frame */
        {"\x01\x00\x0cserver:rulesX", 16, 1, NOTICE_INFO, ""}, /* bytes after the action */
        {"\x02\x00\x0cserver:rules", 15, 0, -1, ""},           /* not negotiated: text only */
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        srv.notices = cases[i].negotiated;
        const size_t text = i ? 7 : 1000;

        frame[0] = (uint8_t)(text >> 8);
        frame[1] = (uint8_t)text;
        memset(frame + 2, 'x', text);
        memcpy(frame + 2, "Restart", 7);
        memcpy(frame + 2 + text, cases[i].trailer, cases[i].trailer_bytes);
        reader r = {frame, 2 + text + cases[i].trailer_bytes};

        notice[0] = 0;
        mp_net_notice(&r);
        assert(strlen(notice) == (i ? 7 : sizeof notice - 1) && !memcmp(notice, "Restart", 7));
        assert(notice_kind == cases[i].kind && !strcmp(notice_action, cases[i].action));
    }
    /* A full 24-character key. */
    const char key[] = "\x01\x00\x1fserver:abcdefghijklmnopqrstu_09";

    srv.notices = 1;
    frame[0] = 0;
    frame[1] = 1;
    frame[2] = 'A';
    memcpy(frame + 3, key, sizeof key - 1);
    reader r = {frame, 3 + sizeof key - 1};

    mp_net_notice(&r);
    assert(notice_kind == NOTICE_WARNING && !strcmp(notice_action, "abcdefghijklmnopqrstu_09"));

    /* The player's YES sends the key alone and value zero. */
    srv.out_len = 0;
    rac3_mp_net_ui_action("rules", 0, NULL);
    r = (reader){srv.out, srv.out_len};
    assert(
        mp_net_rd_i32(&r) == 13 && mp_net_rd_u8(&r) == PACKET_UI && mp_net_rd_u8(&r) == UI_ACTION
    );
    char text[16];

    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "rules") && !mp_net_rd_i32(&r) && !r.n);

    /* What was typed on a server's page follows the value. */
    srv.out_len = 0;
    rac3_mp_net_ui_action("team", 0, "Blackwater");
    r = (reader){srv.out, srv.out_len};
    assert(
        mp_net_rd_i32(&r) == 24 && mp_net_rd_u8(&r) == PACKET_UI && mp_net_rd_u8(&r) == UI_ACTION
    );
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "team") && !mp_net_rd_i32(&r));
    mp_net_rd_text(&r, text, sizeof text);
    assert(!strcmp(text, "Blackwater") && !r.n);
    srv.out_len = 0;
    srv.notices = 0;
    srv.stream = NULL;
}

/* Room changes, private receipts and voice revisions never use retail type one. */
static void named_room_test(void) {
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.session = 10;
    srv.login = LOGIN_OFFER;
    srv.state = 1;
    const uint8_t bytes[22] = {[21] = OFFER_CHAT | OFFER_FILTERS | OFFER_ROOMS | OFFER_INVITES};
    reader hello = {bytes, sizeof bytes};

    social_answer = "12 1 426f62";
    login_offer(&srv, &hello);
    assert(srv.rooms && srv.invites && mp_room_friend(12));
    assert(srv.out[4] == 26 && srv.out[5] == 1 && srv.out[6] == 1);
    const uint8_t list[] = {0, 0, 2, 0, 1, 'A', 2, 0, 1, 'B', 1};

    for (size_t n = 0; n < sizeof list; ++n) {
        assert(!city_frame(26, (reader){list, n}));
        assert(!mp_rooms()->count);
    }

    assert(city_frame(26, (reader){list, sizeof list}));
    const uint8_t changes[] = {1, 0, 60, 1, 65};

    assert(!city_frame(26, (reader){changes, sizeof changes}));
    assert(mp_rooms()->rows[0].players == 2);
    assert(city_frame(26, (reader){changes, 3}));
    assert(mp_rooms()->rows[0].players == 60 && mp_room_join(1));
    assert(!mp_rooms()->selected);
    uint8_t members[6 + 64 * 17] = {0, 0, 0, 0, 64};

    for (int i = 0; i < 64; ++i) {
        uint8_t* row = members + 5 + 17 * i;

        row[3] = i + 1;
        row[5] = 1;
        row[6] = 'A';
        row[15] = 255;
    }

    assert(read_roster((reader){members, sizeof members}));
    int count;

    assert(mp_room_players(&count)[63].session == 64 && count == 64);
    const uint8_t voice[] = {0, 0, 0, 5, 0, 2, 0, 0, 0, 10, 1, 0, 0, 0, 64, 1};

    on_frame(PACKET_VOICE_ROSTER, &(reader){voice, sizeof voice});
    assert(openrac_online.members[63].voice == 2);
    const uint8_t line[] = {1, 0, 0, 0, 64, 0,  1, 'B', 0, 0, 0,   0, 0,  0,
                            0, 7, 0, 0, 0,  10, 0, 0,   0, 1, 'N', 1, 'R'};
    const uint8_t receipt[48] = {0, 0, 0, 64, 0, 0, 0, 1};

    mp_filters_packet(PARTY_EVIDENCE, (reader){receipt, sizeof receipt});
    const int public_count = openrac_online.lines;

    on_frame(PACKET_WHISPER, &(reader){line, sizeof line});
    assert(openrac_online.lines == public_count);
    assert(mp_room_report(64, "Abusive whisper"));
    assert(!strcmp(mp_whispers(&count)[0].text, "NR") && count == 1 && !lobby_queued);
    assert(mp_whisper(64, "reply") && !mp_whisper(64, "reply"));
    assert(mp_room_block(64, 7, 1));
    assert(!city_frame(27, (reader){line, sizeof line}));
    const uint8_t repeated[] = {2, 0, 0, 0, 0, 65, 0, 1, 'B', 0, 0,   0,
                                0, 0, 0, 0, 8, 0,  0, 0, 2,   0, 'H', 'i'};
    assert(city_frame(26, (reader){list, sizeof list}));
    const uint8_t history_receipt[48] = {0, 0, 0, 65, 0, 0, 0, 2};

    for (int i = 0; i < 2; ++i) {
        mp_filters_packet(PARTY_EVIDENCE, (reader){history_receipt, sizeof history_receipt});
        assert(city_frame(26, (reader){repeated, sizeof repeated}));
    }

    assert(!strcmp(mp_room_lines(&count)[0].text, "Hi") && count == 1);
    social_answer = NULL;
    mp_net_link_close(&srv);
    mp_chat_logout();
    memset(&srv, 0, sizeof srv);
}

/* A server's refusal of the player's own line says why, at most once per reason in five
 * seconds, and only as CHAT2 channel 3 with reason 0 or 1, a message id and no body. */
static void test_a_refusal_says_why_once(void) {
    srv.session = 10;
    room.in = 0;
    openrac_online.lines = 0;
    const uint8_t quick_only[] = {CHAT_REFUSED, 1, 0, 0, 0, 5};
    const uint8_t muted_line[] = {CHAT_REFUSED, 0, 0, 0, 0, 6};
    assert(!read_line(PACKET_CHAT2, (reader){quick_only, sizeof quick_only - 1}, srv.session));
    assert(read_line(PACKET_CHAT2, (reader){quick_only, sizeof quick_only}, srv.session));
    assert(openrac_online.lines == 1 && openrac_online.history[0].channel == CHAT_LOBBY);
    assert(
        !strcmp(openrac_online.history[0].text, "Finish a few games to type. Quick chat works.")
    );
    /* The same reason again, well within five seconds, adds nothing. */
    assert(read_line(PACKET_CHAT2, (reader){quick_only, sizeof quick_only}, srv.session));
    assert(openrac_online.lines == 1);
    /* An unknown reason, a body, no message id or another sender is no refusal. */
    const uint8_t unknown[] = {CHAT_REFUSED, 2, 0, 0, 0, 7};
    const uint8_t body[] = {CHAT_REFUSED, 0, 0, 0, 0, 8, 'x'};
    const uint8_t no_id[] = {CHAT_REFUSED, 0, 0, 0, 0, 0};
    assert(!read_line(PACKET_CHAT2, (reader){unknown, sizeof unknown}, srv.session));
    assert(!read_line(PACKET_CHAT2, (reader){body, sizeof body}, srv.session));
    assert(!read_line(PACKET_CHAT2, (reader){no_id, sizeof no_id}, srv.session));
    assert(!read_line(PACKET_CHAT2, (reader){muted_line, sizeof muted_line}, 20));
    assert(openrac_online.lines == 1);
    /* The other reason has its own line and its own quiet time. */
    assert(read_line(PACKET_CHAT2, (reader){muted_line, sizeof muted_line}, srv.session));
    assert(openrac_online.lines == 2);
    assert(!strcmp(openrac_online.history[1].text, "Your chat is muted on this server."));
    openrac_online.lines = 0;
    srv.session = 0;
}

/* Quick chat only shows a lobby line typed as a preset, with its phrase id, and no whisper. */
static void test_quick_only_shows_presets_sent_as_text(void) {
    /* Sender 66 "C", account 66, message 3, format 0, then the text. */
    const uint8_t ready[] = {0, 0,  0, 66, 0, 1, 'C', 0,   0,   0,   0,   0,  0,
                             0, 66, 0, 0,  0, 3, 0,   'R', 'e', 'a', 'd', 'y'};
    const uint8_t hello[] = {0, 0,  0, 66, 0, 1, 'C', 0,   0,   0,   0,   0,  0,
                             0, 66, 0, 0,  0, 4, 0,   'h', 'e', 'l', 'l', 'o'};
    /* The same sender whispers "Ready" to session 10 as message 5. */
    const uint8_t whisper[] = {0,  0, 0, 66, 0,  1, 'C', 0, 0, 0,   0,   0,   0,   0,
                               66, 0, 0, 0,  10, 0, 0,   0, 5, 'R', 'e', 'a', 'd', 'y'};
    srv.session = 10;
    openrac_online.lines = 0;
    test_quick = 1;
    assert(!city_line((reader){hello, sizeof hello}, 0) && !openrac_online.lines);
    assert(city_line((reader){ready, sizeof ready}, 0) && openrac_online.lines == 1);
    const chat_line* line = &openrac_online.history[0];
    /* "Ready" is phrase 9 of mp_text.c's table. */
    assert(!strcmp(line->text, "Ready") && line->quick == 9 && line->channel == CHAT_LOBBY);
    int count = 0;
    mp_whispers(&count);
    const int whispers = count;
    assert(!city_line((reader){whisper, sizeof whisper}, 1));
    test_quick = 0;
    assert(city_line((reader){whisper, sizeof whisper}, 1));
    mp_whispers(&count);
    assert(count == whispers + 1);
    openrac_online.lines = 0;
    srv.session = 0;
}

/* Rebind on a new socket. Replacing the roster must wait for matching stable seats. */
static unsigned test_network(uint64_t* received, uint64_t* expected) {
    *received = 95;
    *expected = 100;
    return 27;
}

/* A room message of the game's to every other member, told apart by its last byte. */
static void send_event(int channel, int tag) {
    static gaddr data;

    if (!data) {
        data = openrac_guest_static(16);
    }

    GREF(uint8_t, data) = 2;
    GREF(uint8_t, data + 1) = (uint8_t)channel;
    GREF(uint8_t, data + 7) = (uint8_t)tag;
    assert(!dme_relay(0x50, -1, data, 8));
}

/* The last bytes of the game's messages that wait to be sent. */
static int sent_tags(uint8_t* tags) {
    int count = 0;

    for (size_t at = 0; at < srv.out_len;) {
        reader r = {srv.out + at, 4};
        const size_t n = (size_t)mp_net_rd_i32(&r);

        /* The room's own messages are another kind. */
        if (srv.out[at + 4] == PACKET_RELAY
            && (srv.out[at + 9] == RELAY_TYPED || srv.out[at + 9] == RELAY_ROOM_PACKET)) {
            tags[count++] = srv.out[at + 4 + n - 1];
        }

        at += 4 + n;
    }

    return count;
}

/* After a resume each side gets the events the last connection lost, in order and once. */
static void replay_test(void) {
    static const uint8_t lost[] = {2, 4, 6}, later[] = {9, 6, 7};

    setup();
    openrac_transport stream = {.socket = -1};
    srv.stream = &stream;
    srv.state = srv.rooms = srv.verified_index = 1;
    srv.login = LOGIN_READY;
    memset(peer_key, 'a', 64);
    strcpy(room.code, "ABCDEF");
    openrac_online.active = 1;
    openrac_online.count = 2;
    dme.heroes_ready = 0;
    mp_resume_clear();

    const uint8_t token[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    assert(!mp_resume_offer((reader){token, 8}, 1));
    mp_resume_repeats();
    srv.out_len = 0;
    send_event(CHANNEL_UNIT_MESSAGE, 1);
    send_event(CHANNEL_UNIT_MESSAGE, 2);
    send_event(CHANNEL_WEAPON_FIRE, 3);

    /* An event that waits here stays, movement does not. */
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 1);
    mp_replay_receive();
    assert(dme.queued == 1);
    mp_net_link_close(&srv);
    assert(dme.queued == 1 && !srv.out_len);

    /* Meanwhile shots are dropped, and what lasts is kept. */
    send_event(CHANNEL_UNIT_MESSAGE, 4);
    send_event(CHANNEL_WEAPON_FIRE, 5);
    send_event(CHANNEL_DAMAGE_EVENT, 6);
    assert(!srv.out_len);

    /* The request says how many frames came. */
    srv.stream = &stream;
    srv.state = srv.rooms = 1;
    assert(mp_resume_hello(99) && mp_resume_offer((reader){token, 8}, 1));
    assert(!memcmp(srv.out + srv.out_len - 4, (const uint8_t[]){0, 0, 0, 1}, 4));

    /* The server has the first frame only. */
    uint8_t tags[8];
    const uint8_t info[] = {PARTY_INFO, 0, 6,  'A', 'B', 'C', 'D', 'E', 'F', 0,  0, 0, 10,  2, 0,
                            0,          0, 10, 0,   1,   'A', 0,   0,   0,   20, 0, 1, 'B', 0, 0};
    const uint8_t seats[] = {PARTY_SLOTS, 2, 0, 0, 0, 10, 0, 0, 0, 0, 20, 1, 8};

    assert(mp_resume_hello(10) && mp_resume_offer((reader){token, 8}, 1));
    mp_resume_delivered(1);
    srv.out_len = 0;
    mp_net_on_party(&(reader){info, sizeof info});
    mp_net_on_party(&(reader){seats, sizeof seats});
    assert(!mp_resume_active() && room.count == 2);
    assert(sent_tags(tags) == 3 && !memcmp(tags, lost, 3));

    /* The numbers go on from there: 1, the three and the room's own frame make 5. The server gets
     * one more before the link breaks again. */
    srv.out_len = 0;
    send_event(CHANNEL_UNIT_MESSAGE, 8);
    send_event(CHANNEL_UNIT_MESSAGE, 9);
    mp_net_link_close(&srv);
    send_event(CHANNEL_UNIT_MESSAGE, 6);
    send_event(CHANNEL_UNIT_MESSAGE, 7);
    srv.stream = &stream;
    srv.state = srv.rooms = 1;
    assert(mp_resume_hello(99) && mp_resume_offer((reader){token, 8}, 1));
    assert(mp_resume_hello(10) && mp_resume_offer((reader){token, 8}, 1));
    mp_resume_delivered(6);
    srv.out_len = 0;
    mp_net_on_party(&(reader){info, sizeof info});
    mp_net_on_party(&(reader){seats, sizeof seats});
    assert(sent_tags(tags) == 3 && !memcmp(tags, later, 3));

    mp_reconnect_cancel();
    mp_resume_clear();
    mp_net_party_gone();
    mp_chat_logout();
    memset(&srv, 0, sizeof srv);
    srv_up = 0;
}

/* Breaks the game server's link in a match with session 20, whose frames the server keeps. */
static void break_link(openrac_transport* stream) {
    const uint8_t token[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    srv.stream = stream;
    srv.state = srv.rooms = srv.verified_index = 1;
    srv.login = LOGIN_READY;
    memset(peer_key, 'a', 64);
    strcpy(room.code, "ABCDEF");
    openrac_online.active = 1;
    openrac_online.count = 2;

    if (!mp_resume_active()) {
        mp_resume_clear();
        assert(!mp_resume_offer((reader){token, 8}, 1));
        mp_resume_repeats();
    }

    mp_net_link_close(&srv);
    assert(mp_resume_active() && !srv.state_repeat);
}

/* Brings the link back, up to the room's INFO and SLOTS. Session 20 is there, away or gone. */
static void link_back(openrac_transport* stream, int members, int away) {
    const uint8_t token[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint8_t info[] = {PARTY_INFO, 0,   6, 'A', 'B', 'C', 'D', 'E', 'F', 0, 0, 0,  10,
                            2,          0,   0, 0,   10,  0,   1,   'A', 0,   0, 0, 20, 0,
                            1,          'B', 0, 0,   0,   0,   0,   0,   1,   0, 0, 0,  20};
    const uint8_t alone[] = {PARTY_INFO, 0, 6, 'A', 'B', 'C', 'D', 'E', 'F', 0, 0, 0,
                             10,         1, 0, 0,   0,   10,  0,   1,   'A', 0, 0};
    const uint8_t seats[] = {PARTY_SLOTS, 2, 0, 0, 0, 10, 0, 0, 0, 0, 20, 1, 8};
    const uint8_t seat[] = {PARTY_SLOTS, 1, 0, 0, 0, 10, 0, 8};

    srv.stream = stream;
    srv.state = srv.rooms = 1;
    assert(mp_resume_hello(99) && mp_resume_offer((reader){token, 8}, 1));
    assert(mp_resume_hello(10) && mp_resume_offer((reader){token, 8}, 1));
    srv.state_relay = srv.state_repeat = 1;

    if (members == 1) {
        assert(mp_net_enqueue(PACKET_PARTY, (reader){alone, sizeof alone}));
        assert(mp_net_enqueue(PACKET_PARTY, (reader){seat, sizeof seat}));
    } else {
        /* The epoch and the list of who is away end the packet. */
        assert(mp_net_enqueue(PACKET_PARTY, (reader){info, sizeof info - (away ? 0 : 9)}));
        assert(mp_net_enqueue(PACKET_PARTY, (reader){seats, sizeof seats}));
    }
}

/* A match on a map whose units and damage messages the game takes. */
static void start_match(void) {
    setup();
    overlay = 40;
    dme.heroes_ready = room.started = srv.state_relay = srv.state_repeat = 1;
    GREF(gaddr, SETTINGS) = 0x50000;
    memset(G(0x500E0), 0xFF, 16);
    GREF(int16_t, 0x500E2) = GREF(int16_t, 0x500E8) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_DAMAGE_EVENT * 4) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_UNIT_MESSAGE * 4) = 0x66C110;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_PLAYER_STATE_STREAM * 4) = 1;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_WEAPON_FIRE * 4) = 1;
    GREF(int, unit_classes[0]) = 0x109A;
    GREF(gaddr, unit_classes[0] + 12) = 1;
    GREF(gaddr, mp_net_map_players() + 0x140) = 0x20000;
    GREF(gaddr, 0x20084) = 0x20100;
    GREF(gaddr, 0x21038) = 0;
    unit_created = 0;
    start_state(5);
}

static void end_match(void) {
    start_state(0);
    mp_reconnect_cancel();
    mp_resume_clear();
    GREF(gaddr, SETTINGS) = 0;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_DAMAGE_EVENT * 4) = 0;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_PLAYER_STATE_STREAM * 4) = 0;
    GREF(gaddr, SETTINGS - 0x1058 + CHANNEL_WEAPON_FIRE * 4) = 0;
    overlay = 39;
    mp_net_party_gone();
    mp_chat_logout();
    memset(&srv, 0, sizeof srv);
    srv_up = 0;
}

/* What a player did before its own link broke still counts when it is sent again to another who was
 * away. Movement does not, and nothing of a player who came into a running match. */
static void away_sender(void) {
    openrac_transport stream = {.socket = -1};

    start_match();
    break_link(&stream);
    link_back(&stream, 2, 1);
    GREF(int, unit_classes[0]) = 0;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    queue_app(20, 0x80, CHANNEL_PLAYER_STATE_STREAM, 0);
    event_count = 0;
    dme_deliver();
    assert(!mp_resume_active() && room.m[1].away && !room.m[1].excluded && dme.reported[1] == 20);

    /* The unit waits for its class like any other. */
    assert(!event_count && dme.queued == 2 && !dme.drops);
    GREF(int, unit_classes[0]) = 0x109A;
    dme_deliver();
    assert(event_count == 1 && events[0] == CHANNEL_UNIT_MESSAGE);
    assert(!dme.queued && dme.drops == 1 && dme.dropped_channel[CHANNEL_PLAYER_STATE_STREAM] == 1);

    /* An update that waits for the unit lets the unit pass. */
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 1);
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    dme_deliver();
    assert(event_count == 2 && dme.queued == 1);
    unit_created = 1;
    dme_deliver();
    assert(event_count == 3 && !dme.queued && dme.drops == 1);
    unit_created = 0;

    /* The link breaks again before all of it was read. */
    GREF(int, unit_classes[0]) = 0;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    break_link(&stream);
    assert(dme.queued == 1);
    link_back(&stream, 2, 1);
    GREF(int, unit_classes[0]) = 0x109A;
    dme_deliver();
    assert(event_count == 4 && events[3] == CHANNEL_UNIT_MESSAGE && !dme.queued);

    /* The game does not know this one yet, and a late joiner has no part in the match. */
    dme.reported[1] = 0;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    dme_deliver();
    assert(event_count == 4 && dme.drops == 2);
    dme.reported[1] = 20;
    room.m[1].excluded = 1;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    dme_deliver();
    room.m[1].away = 0;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    dme_deliver();
    assert(event_count == 4 && dme.drops == 4 && !dme.queued);
    end_match();
}

/* The copy of a hit came, and the link breaks before the game took it. The hit itself is thrown
 * away as the second of the two, so the copy has to stay. */
static void broken_copies(void) {
    openrac_transport stream = {.socket = -1};
    uint8_t hit[2 + 32] = {2, CHANNEL_DAMAGE_EVENT}, shot[2 + 36] = {2, CHANNEL_WEAPON_FIRE};

    start_match();
    shot[4] = 1;

    /* The first hit is sent again. The second came just before the break. The shots may go. */
    event_arrives(PACKET_RELAY_STATE, 1, hit, sizeof hit);
    hit[33] = 1;
    event_arrives(PACKET_RELAY_STATE, 2, hit, sizeof hit);
    event_arrives(PACKET_RELAY, 0, hit, sizeof hit);
    event_arrives(PACKET_RELAY_STATE, 3, shot, sizeof shot);
    assert(dme.queued == 3 && dme.events_first == 1);
    break_link(&stream);
    assert(dme.queued == 2);
    link_back(&stream, 2, 0);
    start_state(6);
    hit[33] = 0;
    event_arrives(PACKET_RELAY, 0, hit, sizeof hit);
    event_count = 0;
    dme_deliver();
    assert(event_count == 2 && events[0] == CHANNEL_DAMAGE_EVENT && events[1] == events[0]);
    assert(!dme.queued && dme.events_first == 2);

    /* The same with the hit first: its late copy is of a generation that ended. */
    hit[33] = 2;
    start_state(5);
    event_arrives(PACKET_RELAY, 0, hit, sizeof hit);
    break_link(&stream);
    link_back(&stream, 2, 0);
    start_state(6);
    event_arrives(PACKET_RELAY_STATE, 4, hit, sizeof hit);
    dme_deliver();
    assert(event_count == 3 && !dme.queued);

    /* The next match begins while a copy waits. Its hit came before that, so it counts too. */
    hit[33] = 3;
    start_state(0);
    start_state(5);
    event_arrives(PACKET_RELAY_STATE, 1, hit, sizeof hit);
    event_arrives(PACKET_RELAY, 0, hit, sizeof hit);
    event_arrives(PACKET_RELAY_STATE, 2, shot, sizeof shot);
    start_state(0);
    start_state(7);
    dme_deliver();
    assert(event_count == 4 && events[3] == CHANNEL_DAMAGE_EVENT && !dme.queued);

    /* The copy came, and then its sender dropped out: the hit counts and the shot does not. */
    hit[33] = 4;
    shot[4] = 2;
    start_state(0);
    start_state(5);
    event_arrives(PACKET_RELAY_STATE, 1, hit, sizeof hit);
    event_arrives(PACKET_RELAY_STATE, 2, shot, sizeof shot);
    room.m[1].away = 1;
    event_arrives(PACKET_RELAY, 0, hit, sizeof hit);
    dme_deliver();
    room.m[1].away = 0;
    assert(event_count == 5 && events[4] == CHANNEL_DAMAGE_EVENT && !dme.queued);

    /* TCP stands still while copies go on for many seconds. Then all the events come at once. */
    for (int tcp = 0; tcp < 2; tcp++) {
        for (int i = 0; i < 600; i++) {
            hit[32] = (uint8_t)(1 + i / 256);
            hit[33] = (uint8_t)i;
            event_arrives(tcp ? PACKET_RELAY : PACKET_RELAY_STATE, 100 + i, hit, sizeof hit);
            event_count = 0;
            dme_deliver();
            assert(event_count == !tcp && !dme.queued);
        }
    }

    /* Who left meanwhile holds up nobody, neither with a copy here nor with what comes again. */
    hit[33] = 5;
    event_arrives(PACKET_RELAY_STATE, 3, hit, sizeof hit);
    break_link(&stream);
    link_back(&stream, 1, 0);
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    dme.heroes_ready = 0;
    dme_deliver();
    assert(room.count == 1 && !dme.queued && srv.stream);
    end_match();
}

/* TCP can bring what is old, as it stands still while UDP goes on. */
static void late_events(void) {
    uint8_t change[2 + 28] = {2, CHANNEL_PLAYER_STATE_CHANGE, 1, 0};
    uint8_t vehicle[2 + 36] = {2, CHANNEL_VEHICLE_UPDATE};
    uint8_t* const packet = change + 2 + CHANGE_PACKET;
    uint8_t* const time = vehicle + 2 + VEHICLE_TIME;

    start_match();

    /* The copy of a later state came, so the earlier one does nothing. The next one counts, also
     * when the game's number starts again. */
    *packet = 250;
    event_arrives(PACKET_RELAY_STATE, 1, change, sizeof change);
    assert(dme.queued == 1);
    *packet = 240;
    event_arrives(PACKET_RELAY, 0, change, sizeof change);
    assert(dme.queued == 1 && dme.drops == 1);
    *packet = 3;
    event_arrives(PACKET_RELAY, 0, change, sizeof change);
    assert(dme.queued == 2 && dme.drops == 1);

    /* The other player of the same console has numbers of its own. */
    *packet = 240;
    change[2 + CHANGE_PLAYER] = 2;
    event_arrives(PACKET_RELAY, 0, change, sizeof change);
    assert(dme.queued == 3 && dme.drops == 1);

    /* The same for a vehicle's place, by its time. The gunner's aim is another thing. */
    vehicle[2 + VEHICLE_UID + 3] = 0x13;
    *time = 90;
    event_arrives(PACKET_RELAY_STATE, 2, vehicle, sizeof vehicle);
    *time = 80;
    event_arrives(PACKET_RELAY, 0, vehicle, sizeof vehicle);
    assert(dme.queued == 4 && dme.drops == 2);
    vehicle[2 + VEHICLE_FLAGS] = VEHICLE_AIM;
    event_arrives(PACKET_RELAY, 0, vehicle, sizeof vehicle);
    *time = 100;
    vehicle[2 + VEHICLE_FLAGS] = 0;
    event_arrives(PACKET_RELAY, 0, vehicle, sizeof vehicle);
    assert(dme.queued == 6 && dme.drops == 2);
    end_match();
}

/* The number of a new generation comes over TCP, so the movement of that generation can be here
 * first. It counts at once, but not in the next match. */
static void early_generation(void) {
    uint8_t sample[48];

    start_match();
    movement_packet(sample, 5, 10);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){sample, sizeof sample}));
    movement_packet(sample, 6, 1);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){sample, sizeof sample}));
    assert(dme.queued == 2 && !dme.drops);
    event_count = 0;
    dme_deliver();
    assert(event_count == 2 && !dme.queued);
    start_state(6);
    assert(state_known(&dme.movement[1], 20, 6, 1) && state_known(&dme.movement[1], 20, 5, 11));

    /* Not heard for as long as a countdown takes: this may be another match. */
    dme.movement[1].heard_ms -= NEXT_MATCH_MS;
    movement_packet(sample, 7, 1);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){sample, sizeof sample}));
    assert(!dme.queued && dme.drops == 1);
    start_state(7);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){sample, sizeof sample}));
    assert(dme.queued == 1);
    start_state(0);
    movement_packet(sample, 8, 1);
    assert(mp_net_enqueue(PACKET_RELAY_STATE, (reader){sample, sizeof sample}));
    dme_deliver();
    assert(!dme.queued && event_count == 2);
    end_match();
}

/* An older game has two players on one console, whose datagrams can swap places. */
static void swapped_seats(void) {
    start_match();
    openrac_online.state_receive = receive_state;
    bundle_arrives(5, 2, 2, 0);
    state_size = movement_packet(state_body, 5, 1);
    state_body[39] = 2;
    mp_net_drain_state();
    assert(dme.queued == 2 && !dme.drops);
    openrac_online.state_receive = NULL;
    end_match();
}

/* A message that nothing resolves costs one connection, not every one after it. */
static void unresolved_test(void) {
    openrac_transport stream = {.socket = -1};

    start_match();
    break_link(&stream);
    link_back(&stream, 2, 0);
    GREF(int, unit_classes[0]) = 0;
    queue_app(20, 0x50, CHANNEL_UNIT_MESSAGE, 0);
    queue_app(30, 0x50, CHANNEL_MATCH_STATE, 0);
    queue_app(30, 0x50, CHANNEL_MATCH_STATE, 0);
    dme_deliver();
    assert(dme.queued == 3 && srv.stream);

    for (net_event* e = dme.first; e; e = e->next) {
        e->since -= 31000;
    }

    dme_deliver();
    assert(dme.queued == 2 && !srv.stream && mp_resume_active());

    /* Nobody knows the sender of the other two. */
    dme_deliver();
    assert(dme.queued == 1);
    link_back(&stream, 2, 0);
    dme_deliver();
    assert(!dme.queued && srv.stream && !mp_resume_active());
    end_match();
}

static void reconnect_test(void) {
    setup();
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.state = srv.rooms = srv.verified_index = 1;
    srv.login = LOGIN_READY;
    srv.account = 77;
    memset(peer_key, 'a', 64);
    openrac_online.network = test_network;
    room.host = 20;
    server_clock.accepted = 2;
    server_clock.rtt = 33;
    mp_connection_tick();
    uint8_t echo[] = {5, 0, 0, 0, 20, 0, 0, 0, 0, 0, 0, 0, 0};

    memcpy(echo + 5, srv.out + srv.out_len - 8, 8);
    mp_connection_reply((reader){echo, sizeof echo});
    mp_connection_info link = mp_connection();

    assert(link.host_ms >= 0 && link.server_ms == 33 && link.loss_percent == 5.0);
    assert(link.udp && link.bound && !link.state_healthy && link.running);
    assert(link.tls && !strcmp(link.certificate, "leaf") && !strcmp(link.server_key, peer_key));
    openrac_online.network = NULL;
    room.host = 10;
    mp_resume_endpoint("city", "7770");
    strcpy(room.code, "ABCDEF");
    room.origin = 121;
    openrac_online.active = 1;
    openrac_online.count = 2;
    const uint8_t token[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    assert(!mp_resume_offer((reader){token, 8}, 1));
    openrac_online.voice.mute_until = -1;
    openrac_online.voice.mute_received = 1;
    mp_net_link_close(&srv);
    assert(openrac_voice_mute_seconds(mp_net_host_ms()) == -1);
    assert(mp_reconnect().reconnecting && mp_reconnect().seconds_left == 120 && room.in);
    srv.stream = &stream;
    srv.state = srv.rooms = 1;
    assert(mp_resume_hello(99) && mp_resume_offer((reader){token, 8}, 1));
    const uint8_t clear[] = {11, 0, 0, 0, 0};

    srv.admin = 1;
    assert(mp_admin_packet(PACKET_ADMIN, (reader){clear, sizeof clear}));
    assert(openrac_voice_mute_seconds(mp_net_host_ms()) == -1);
    assert(srv.login == LOGIN_OFFER && srv.out[4] == PACKET_PARTY && srv.out[5] == PARTY_RESUME);
    assert(!memcmp(srv.out + srv.out_len - 8, token, 8));
    assert(mp_resume_hello(10) && mp_resume_offer((reader){token, 8}, 1));
    assert(mp_admin_packet(PACKET_ADMIN, (reader){clear, sizeof clear}));
    assert(!openrac_voice_mute_seconds(mp_net_host_ms()));
    assert(
        srv.login == LOGIN_READY && srv.session == 10 && srv.account == 77 && srv.verified_index
    );
    const uint8_t info[] = {PARTY_INFO, 0, 6, 'A', 'B', 'C', 'D', 'E', 'F', 0, 0, 0,
                            10,         1, 0, 0,   0,   10,  0,   1,   'A', 0, 0};
    const uint8_t seats[] = {PARTY_SLOTS, 1, 0, 0, 0, 10, 0, 8};

    mp_net_on_party(&(reader){info, sizeof info});
    assert(mp_resume_active() && room.count == 2);
    mp_net_on_party(&(reader){seats, sizeof seats});
    assert(!mp_resume_active() && room.count == 1 && room.origin == 121 && !dme.reported[1]);
    mp_net_link_close(&srv);
    assert(mp_resume_active());
    mp_reconnect_cancel();
    assert(!mp_resume_pump() && !mp_resume_active());
    mp_net_party_gone();
    mp_chat_logout();
    memset(&srv, 0, sizeof srv);
    srv_up = 0;
}

/* Rank only eligible rows, then exercise cancel while searching, joining and creating. */
static void match_test(void) {
    openrac_transport stream = {.socket = -1};

    srv.stream = &stream;
    srv.session = 10;
    srv.login = LOGIN_READY;
    srv.state = srv.filters = srv.rooms = srv.invites = 1;
    openrac_online.filters.platform = openrac_online.input = 0;
    lobby.games_count = 4;
    contacts.known = 1;
    contacts.friends[0] = 77;

    for (int i = 0; i < 4; ++i) {
        listed_game* game = lobby.games + i;

        *game = (listed_game){
            .max = 8,
            .players = 2,
            .world = M_WORLD_LISTED + i,
            .policy = {.revision = 1, .platforms = 31, .inputs = 63, .latency_ms = 40 + i * 30}
        };
        snprintf(game->code, sizeof game->code, "AAAAA%d", i);
    }

    lobby.games[0].policy.inputs = 2;
    lobby.games[1].policy.flags = MP_LOCKED;
    lobby.games[3].ad.roster = (lobby_roster){.count = 1, .account = {77}};
    assert(mp_quick_start(0) && best_match(1) == 3);
    srv.quick_match = 1;
    lobby.games[2].policy.flags = MP_SUITS;
    assert(best_match(1) == 2);
    lobby.games[2].policy.flags = 0;

    /* The advert's map counts from 1: Metropolis cannot be shared by two players here. */
    lobby.games[3].ad.field3 = 5 << 3;
    assert(mp_net_advert_map(&lobby.games[3].ad) == 4);
    assert(best_match(1) == 3 && best_match(2) == 2);
    lobby.games[3].ad.field3 = 0;
    match.asked = 1;
    mp_match_listed();
    assert(match.progress.step == MP_MATCH_SEARCH && !lobby.join_waiting);
    match.started -= PARTY_GIVE_UP_MS;
    mp_match_tick();
    assert(lobby.join_waiting && !strcmp(lobby.join_code, "AAAAA3"));
    mp_match_cancel();
    srv.quick_match = 0;
    assert(mp_quick_start(0));

    lobby.games[3].policy.reserved = 5;
    assert(best_match(2) == 2);
    lobby.games[3].policy.reserved = 0;
    lobby.games[3].ad.roster.count = 0;
    assert(best_match(1) == 2);
    lobby.games[3].policy.latency_ms = 100;
    lobby.games[2].players = 3;
    assert(best_match(1) == 3);
    mp_match_cancel();
    assert(mp_match_state().step == MP_MATCH_CANCELLED);
    lobby.listed_ms = 0;
    assert(mp_quick_start(-1));
    mp_match_tick();
    mp_match_listed();
    assert(lobby.join_waiting && !strcmp(lobby.join_code, "AAAAA3"));
    mp_match_cancel();
    assert(!lobby.join_waiting);
    lobby.listed_ms = 0;
    assert(mp_quick_start(2));
    mp_match_tick();
    mp_match_listed();
    assert(lobby.create_waiting && (lobby.own.field3 >> 11) == 2);
    mp_match_cancel();
    assert(!lobby.create_waiting);

    /* The online menu's quick match joins the same game, but makes none of its own. */
    lobby.listed_ms = 0;
    assert(mp_quick_find(-1) && !mp_quick_find(3));
    mp_match_tick();
    mp_match_listed();
    assert(lobby.join_waiting && !strcmp(lobby.join_code, "AAAAA3"));
    mp_match_cancel();
    lobby.listed_ms = 0;
    assert(mp_quick_find(2));
    mp_match_tick();
    mp_match_listed();
    assert(mp_match_state().step == MP_MATCH_NONE && !lobby.create_waiting && !lobby.join_waiting);
    mp_match_cancel();
    assert(mp_quick_start(2));
    mp_match_cancel();
    const uint8_t page[] = {3, 0, 1, 0,  0, 0, 20, 0, 1,   'A', 0,   0,   0,   0,
                            0, 0, 0, 77, 0, 0, 0,  6, 'A', 'B', 'C', 'D', 'E', 'F'};
    mp_match_packet((reader){page, sizeof page});
    assert(mp_friend_join(20) && lobby.join_waiting);
    mp_match_cancel();
    const uint8_t note[] = {0, 0,   0, 0, 0, 0, 0, 0, 1, 60, 0, 0, 0, 20, 0,
                            1, 'A', 0, 0, 0, 0, 0, 0, 0, 77, 2, 8, 0, 0};
    int count;

    for (size_t n = 0; n < sizeof note; ++n) {
        mp_match_packet((reader){note, n});
    }

    mp_inbox(&count);
    assert(!count);
    mp_match_packet((reader){note, sizeof note});
    assert(!strcmp(mp_inbox(&count)[0].seats, "2/8") && count == 1);
    assert(mp_invite_answer(1, 0) && !mp_invite_answer(1, 1));
    uint8_t detailed[sizeof note + ADVERT_BASE] = {0};

    memcpy(detailed, note, sizeof note);
    detailed[sizeof note - 2] = ADVERT_BASE >> 8;
    detailed[sizeof note - 1] = ADVERT_BASE & 255;
    detailed[sizeof note] = ADVERT_VERSION;
    put32(detailed + sizeof note + 5, 8);
    put32(detailed + sizeof note + 29, (1 << 11) | (2 << 3));
    on_frame(PACKET_INVITE, &(reader){detailed, sizeof detailed});
    const mp_invitation* invitation = mp_inbox(&count);

    assert(
        count == 1 && !strcmp(invitation->map, "Hoven Gorge") && !strcmp(invitation->mode, "CTF")
    );
    match.until[0] = mp_net_host_ms() - 1;
    assert(!mp_invite_answer(1, 1));
    mp_match_packet((reader){note, sizeof note});
    assert(mp_invite_answer(1, 1));
    const uint8_t grant[] = {4,   0,   6,   'A', 'B', 'C', 'D', 'E', 'F', 0, 9,  'K', 'e', 'y',
                             ' ', '#', 'A', 'B', 'C', 'D', 2,   8,   0,   0, 0,  0,   0,   0,
                             0,   2,   9,   0,   0,   31,  63,  0,   40,  0, 80, 0,   0};
    mp_match_packet((reader){grant, sizeof grant});
    assert(!strcmp(match.game.host, "Player #ABCD"));
    assert(
        !strcmp(lobby.join_code, "ABCDEF") && lobby.join_capacity == 8 && lobby.join_revision == 2
    );
    const uint8_t reservation[8] = {1};

    srv.out_len = 0;
    mp_filters_packet(PARTY_RESERVED, (reader){reservation, sizeof reservation});
    assert(srv.out[4] == PACKET_PARTY && srv.out[5] == PARTY_RESERVED);
    const uint8_t info[] = {PARTY_INFO, 0, 6,  'A', 'B', 'C', 'D', 'E', 'F', 0,  0, 0, 20,  2, 0,
                            0,          0, 20, 0,   1,   'B', 0,   0,   0,   10, 0, 1, 'A', 0, 0};
    const uint8_t seats[] = {PARTY_SLOTS, 2, 0, 0, 0, 20, 0, 0, 0, 0, 10, 1, 8};

    server_clock.known = 1;
    const int queued = lobby_queued;

    mp_net_on_party(&(reader){info, sizeof info});
    assert(mp_match_state().step == MP_MATCH_JOIN && !room.in);
    mp_net_on_party(&(reader){seats, sizeof seats});
    assert(mp_match_state().step == MP_MATCH_READY && mp_match_state().world == M_WORLD_LISTED - 1);
    assert(lobby_queued == queued && mp_match_game(room.world) && lobby.games_count == 4);
    assert(mp_invite(30) && !mp_invite(20));
    mp_net_party_leave();
    mp_match_tick();
    assert(mp_match_state().step == MP_MATCH_IDLE);
    lobby.listed_ms = 0;
    assert(mp_quick_start(1));
    mp_match_tick();
    const uint8_t empty[] = {PARTY_LIST2, 1, 0};

    mp_net_on_party(&(reader){empty, sizeof empty});
    assert(mp_match_state().step == MP_MATCH_CREATE);
    const uint8_t own[] = {PARTY_INFO, 0, 6, 'A', 'B', 'C', 'D', 'E', 'G', 0, 0, 0,
                           10,         1, 0, 0,   0,   10,  0,   1,   'A', 0, 0};
    const uint8_t own_slot[] = {PARTY_SLOTS, 1, 0, 0, 0, 10, 0, 8};

    mp_net_on_party(&(reader){own, sizeof own});
    mp_net_on_party(&(reader){own_slot, sizeof own_slot});
    assert(mp_match_state().step == MP_MATCH_READY && mp_match_state().world == M_WORLD_OWN);
    assert(room.host == 10 && lobby_queued == queued && (lobby.own.field3 >> 11) == 1);
    mp_net_party_leave();
    mp_net_link_close(&srv);
}

/* The hub and a direct, fragmented status probe share one strict metadata format. */
static void browser_test(void) {
    const uint8_t added[] =
        {SERVERS_ADDED,
         0,
         0,
         0,
         1,
         0,
         2,
         'E',
         'U',
         0,
         1,
         'B',
         0,
         1,
         'a',
         0,
         0,
         30,
         90,
         0,
         0,
         0,
         4,
         0,
         0,
         0,
         2,
         0,
         2,
         'G',
         'G',
         0,
         0,
         0,
         64,
         7,
         5,
         0,
         0,
         0,
         1};
    net_login.hubless = 0;
    lobby.regions_count = 0;
    on_servers(&(reader){added, sizeof added});
    contacts.friends[0] = 77;
    contacts.known = 1;
    mp_server_presence(77, "a", 7770);
    mp_server_presence(77, "a", 7770);
    mp_server_presence(88, "a", 7770);
    int count;
    const mp_server_row* rows = mp_servers(&count);

    assert(count == 1 && rows->capacity == 64 && rows->players == 4 && rows->games == 2);
    assert(!rows->added && rows->friends_here == 1 && rows->voice && !rows->ranked && rows->locked);
    assert(rows->admins == 1 && rows->modes == 7 && !strcmp(rows->description, "GG"));
    const uint8_t change[] = {SERVERS_CHANGED, 0, 0, 0, 1, 0, 0, 0, 9, 0, 0, 0, 3, 0, 5, 'x'};

    on_servers(&(reader){change, sizeof change});
    assert(mp_servers(&count)->players == 4);
    const uint8_t status[] =
        {PACKET_STATUS, 2,   0, 1, 'Q', 0, 2, 'N', 'A', 0, 0, 0, 9, 0, 0, 0, 3, 0, 2,
         'G',           'G', 0, 0, 1,   0, 1, 3,   0,   0, 0, 2};
    net_city city = {0};

    for (size_t n = 0; n < sizeof status; ++n) {
        assert(!status_reply(&city, (reader){status, n}));
    }

    /* The player's own server is asked for the same over a connection of its own. */
    int pair[2];

    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    const uint8_t prefix[] = {0, 0, 0, sizeof status};

    assert(
        send(pair[1], prefix, 4, 0) == 4 && send(pair[1], status, sizeof status, 0) == sizeof status
    );
    atomic_store(&status_host, "own.example");
    atomic_store(&status_socket, pair[0]);
    const int own = mp_servers_add("own.example");

    assert(own == 1 && mp_servers(&count)[own].added && count == 2);

    for (int i = 0; i < 5000 && mp_servers(&count)[own].pending; i++) {
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }

    rows = mp_servers(&count);
    assert(rows[own].live && rows[own].capacity == 256 && rows[own].players == 9);
    assert(rows[own].games == 3 && rows[own].ping_ms >= 0 && !strcmp(rows[own].name, "Q"));
    uint8_t request[6];

    assert(recv(pair[1], request, 6, 0) == 6 && request[4] == PACKET_STATUS && request[5] == 2);
    close(pair[1]);

    /* One that is gone says so, and does not hold up the list. */
    browser.refreshed = 0;
    mp_servers_refresh();

    for (int i = 0; i < 5000 && mp_servers(&count)[own].pending; i++) {
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }

    assert(!mp_servers(&count)[own].live && mp_servers(&count)[own].ping_ms == -1);
    forget_servers();
    lobby.regions_count = 0;
    mp_servers_close();
}

/* A saved list must keep working when the account or city changes. */
static void filter_settings(void) {
    mp_listing row = {.host_platform = 0, .host_input = 4, .latency_ms = 90, .flags = MP_FULL};
    chat_member player = {.session = 410, .account = 510};

    openrac_game_set_option("game_chat_events", 0);
    assert(!announce(&player));
    openrac_game_set_option("game_chat_events", 1);
    assert(announce(&player));
    player.session++;
    assert(!announce(&player));
    assert(mp_filter_step(0, MP_FILTER_TRUST, 1) && !mp_filters_show(&row, 4));
    row.flags |= MP_TRUSTED;
    assert(mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_TRUST, -1));
    assert(mp_filter_step(0, MP_FILTER_LOCKED, 1));
    row.flags |= MP_LOCKED;
    assert(!mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_LOCKED, -1));
    row.flags = MP_FULL;
    assert(mp_filter_count(0) == MP_FILTER_COUNT);
    assert(mp_filter_count(1) == MP_FILTER_COUNT && !mp_filter_name(1, MP_FILTER_COUNT));
    assert(mp_filter_step(0, MP_FILTER_INPUT, 1));
    assert(!mp_filters_show(&row, 4));
    row.host_input = 5;
    assert(mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_PING, 1));
    assert(mp_filter_step(1, MP_FILTER_PING, -1));
    mp_filters_logout();
    assert(mp_filter_ping(1) == 500 && mp_filter_ping(0) == 50);
    assert(!mp_filters_show(&row, 4));
    row.latency_ms = 30;
    assert(mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_FULL, 1));
    assert(!mp_filters_show(&row, 4));
    row.flags = MP_LOCKED;
    assert(mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_WINDOWS, 1) && !mp_filters_show(&row, 4));
    assert(mp_filter_step(0, MP_FILTER_WINDOWS, -1));
    memset(row.host_key, 'b', 64);
    social_answer = row.host_key;
    mp_filters_refresh_blocks();
    assert(!mp_filters_show(&row, 4));
    social_answer = "bad";
    mp_filters_refresh_blocks();
    assert(!mp_filters_show(&row, 4));
    mp_filters_logout();
    assert(mp_filters_show(&row, 4));
    social_answer = NULL;
    memset(saved_keys, 0, sizeof saved_keys);
}

/* Mutate untrusted lengths, packet opcodes, suffixes and roster fields with a reproducible seed. */
static void moderation_fuzz(void) {
    uint32_t seed = 12345;
    uint8_t data[513];
    game_advert advert;

    for (unsigned i = 0; i < 4096; ++i) {
        for (unsigned j = 0; j < sizeof data; ++j) {
            seed = seed * 1664525u + 1013904223u;
            data[j] = (uint8_t)(seed >> 24);
        }

        const size_t n = i % sizeof data;
        reader r = {data, n};

        assert(!mp_admin_packet(255, r));
        data[0] = i % 3 + 1;
        (void)mp_admin_packet(PACKET_ADMIN, r);
        (void)mp_admin_packet(PACKET_SANCTION, r);
        (void)mp_filters_validate(r);
        (void)read_roles(r);
        data[0] = ADVERT_VERSION;

        if (mp_net_advert_read(&advert, &r, n)) {
            assert(n == ADVERT_BASE || n == ADVERT_BASE + 1u + (size_t)advert.roster.count * 18);
            assert(advert.roster.count <= MEDIUS_PLAYERS);
        }

        assert(r.n == 0);
    }
}

static void admin_pages(void) {
    const uint8_t games[] = {2,   0,   0, 1, 1,   0,   6,   'A', 'B', 'C', 'D',
                             'E', 'F', 0, 1, 'H', 255, 255, 2,   4,   1};
    const uint8_t bans[] = {3,   0, 0, 0,   1, 0, 0,   0,   5,   3,   0,   1,
                            'P', 0, 1, 'A', 0, 1, 'B', 255, 255, 255, 255, 1};
    int page, more;
    assert(mp_admin_ask(MP_GAMES, 0) && srv.out[5] == 2);
    srv.out_len = 0;
    assert(mp_admin_packet(PACKET_ADMIN, (reader){games, sizeof games}));
    assert(mp_admin_count(MP_GAMES, &page, &more) == 1 && !page && more);
    assert(mp_admin_item(MP_GAMES, 0)->capacity == 4);
    assert(mp_admin_close(mp_admin_item(MP_GAMES, 0)->code, "Restart") && srv.out[5] == 5);
    srv.out_len = 0;
    assert(mp_admin_broadcast("Restart in 10 minutes") && srv.out[5] == 6);
    srv.out_len = 0;
    assert(mp_admin_packet(PACKET_ADMIN, (reader){bans, sizeof bans}));
    assert(mp_admin_item(MP_BANS, 0)->seconds == -1 && mp_admin_item(MP_BANS, 0)->allowed);
    assert(mp_admin_ban(20, MP_BAN_IP, 60, "Spam") && srv.out[6] == MP_BAN_IP);
    srv.out_len = 0;
    assert(mp_admin_edit(5, 1440, "Spam") && srv.out[5] == 7);
    srv.out_len = 0;
    assert(mp_admin_lift(5, "Appeal accepted") && srv.out[5] == 8);
    srv.out_len = 0;
    assert(mp_admin_team(20, 1, "Balance") && srv.out[6] == MP_TEAM && srv.out[15] == 1);
    srv.out_len = 0;
    assert(mp_admin_rename(20, 10, "Offensive name") && srv.out[6] == MP_RENAME);
    srv.out_len = 0;
    assert(mp_admin_grant(20, 1, "Moderator") && srv.out[6] == MP_GRANT);
    srv.out_len = 0;
    assert(mp_admin_kick(20, 0, "Spam") && srv.out[6] == MP_KICK);
    srv.out_len = 0;
    assert(strstr(mp_admin_ip_warning(), "Shared"));
}

/* Both listeners can refuse the socket before sending an offer. */
static void test_address_limit(void) {
    const uint8_t body[] = {24, 1};

    srv.login = hub.login = LOGIN_OFFER;
    srv.refusal[0] = hub.refusal[0] = 0;
    on_frame(PACKET_ERROR, &(reader){body, sizeof body});
    assert(!srv.refusal[0]);
    on_frame(PACKET_ERROR, &(reader){body, 1});
    srv_lost(0);
    assert(!strcmp(notice, "Too many connections from your address."));
    notice[0] = 0;
    on_hub_frame(PACKET_ERROR, &(reader){body, 1});
    assert(!strcmp(srv.refusal, "Too many connections from your address."));
    assert(!strcmp(hub.refusal, srv.refusal) && !strcmp(notice, srv.refusal));
}

/* A joint stop never singles out a player whose data agreed with the majority. */
static void test_integrity_notice(void) {
    const uint8_t body[] = "\022\000\031Game data does not match.";

    assert(body[0] == ERROR_GAME_DATA);
    on_frame(PACKET_ERROR, &(reader){body, sizeof body - 1});
    assert(!strcmp(notice, "Game data does not match."));
    on_frame(PACKET_ERROR, &(reader){body, 1});
    assert(!strcmp(notice, "Your game data does not match this server's."));
}

static void protocol_refusals(void) {
    const uint8_t update[] = "\0\012update 2 3";
    const uint8_t old[] = "\0\016server-old 0 0";
    reader why = {update, sizeof update - 1};

    refusal(&srv, ERROR_INCOMPATIBLE, &why);
    assert(!strcmp(srv.refusal, "Please update the game."));
    why = (reader){old, sizeof old - 1};
    refusal(&srv, ERROR_INCOMPATIBLE, &why);
    assert(!strcmp(srv.refusal, "This server is too old."));
    memset(&srv, 0, sizeof srv);
    notice[0] = 0;
}

/* A moderator reads reports, gives a week at most, and keeps nothing of an admin's pages. */
static void moderator_role(void) {
    openrac_transport stream = {0};

    srv.stream = &stream;
    srv.filters = srv.admin = 1;
    srv.login = LOGIN_READY;
    srv.session = 10;
    uint8_t roles[] = {2,  0, 0,  0,   10,  0, 0, 255, 255, MP_ADMIN, 0,   0, 0,
                       20, 0, 95, 255, 255, 0, 0, 3,   'r', 'a',      'c', 0};
    const uint8_t games[] = {MP_GAMES, 0, 0, 0, 0};
    const uint8_t reports[] = {MP_REPORTS, 0, 0, 0, 0};

    assert(read_roles((reader){roles, sizeof roles}));
    assert(mp_admin_packet(PACKET_ADMIN, (reader){games, sizeof games}));
    assert(!mp_admin_count(MP_GAMES, NULL, NULL) && !mp_admin_limit());
    roles[9] = MP_MODERATOR;
    assert(read_roles((reader){roles, sizeof roles}));
    assert(mp_admin_self() == MP_MODERATOR && !mp_admin_manages(mp_admin_self()));
    assert(mp_admin_count(MP_GAMES, NULL, NULL) < 0);
    assert(!mp_admin_packet(PACKET_ADMIN, (reader){games, sizeof games}));
    assert(!mp_admin_ask(MP_GAMES, 0) && !mp_admin_ask(MP_BANS, 0) && mp_admin_ask(MP_REPORTS, 0));
    assert(mp_admin_packet(PACKET_ADMIN, (reader){reports, sizeof reports}));
    assert(!mp_admin_count(MP_REPORTS, NULL, NULL) && mp_admin_evidence(42));
    assert(!mp_admin_review(42, 1) && !mp_admin_broadcast("Hello") && !mp_admin_lift(1, "Spam"));
    assert(mp_admin_length(3, NULL) == 10080 && mp_admin_length(4, NULL) == -1);
    assert(mp_admin_kick(20, 0, "Spam") && mp_admin_ban(20, MP_BAN_KEY, 10080, "Spam"));
    assert(
        !mp_admin_ban(20, MP_BAN_KEY, 0, "Spam") && !mp_admin_ban(20, MP_BAN_KEY, 43200, "Spam")
    );
    assert(!mp_admin_chat(20, 0, "Spam"));
    roles[9] = MP_MODERATOR + 1;
    assert(!read_roles((reader){roles, sizeof roles}));
    mp_filters_reset();
    memset(&srv, 0, sizeof srv);
}

/* Negotiate the extension and reject every truncated row before publishing anything. */
/* Gives the custom maps a packet of `size` bytes. */
static void map_packet(const uint8_t* bytes, size_t size) {
    mp_custom_receive((struct mp_custom_frame){bytes, size});
}

/* Writes an offer of two maps to `out`: number 1 on map 40 and number 2 on map 43. */
static size_t map_offer(uint8_t out[256]) {
    static const char* const names[] = {"Rooftops", "Old Docks"};
    size_t n = 0;

    out[n++] = MAPS_OFFER;
    memset(out + n, 0x5A, 16);
    n += 16;
    out[n++] = 2;

    for (int i = 0; i < 2; i++) {
        const uint8_t length = (uint8_t)strlen(names[i]);

        out[n++] = 0;
        out[n++] = (uint8_t)(i + 1);
        memset(out + n, i + 1, 32);
        n += 32;
        out[n++] = 0;
        out[n++] = 0;
        out[n++] = 1000 >> 8;
        out[n++] = 1000 & 0xFF;
        out[n++] = i == 0 ? 40 : 43;
        out[n++] = 0;
        out[n++] = length;
        memcpy(out + n, names[i], length);
        n += length;
        out[n++] = 0;
        out[n++] = 1;
        out[n++] = 'M';
    }

    return n;
}

/* The server's own maps: the offer, the room's map, who has it, and a wrong packet of each kind. */
static void custom_maps(void) {
    static openrac_transport stream = {.socket = -1};
    uint8_t offer[256];
    const size_t size = map_offer(offer);
    const net_link link = srv;

    const struct net_room_state before = room;

    srv.stream = &stream;
    srv.login = LOGIN_READY;
    srv.session = 10;
    srv.out_len = 0;
    room = (struct net_room_state){.in = 1,
                                   .capacity = 8,
                                   .count = 2,
                                   .host = 10,
                                   .m = {{.id = 10}, {.id = 20, .index = 1}}};
    snprintf(peer_key, sizeof peer_key, "%064d", 7);
    snprintf(srv.host, sizeof srv.host, "example.org");
    mp_custom_link_opened();
    mp_custom_left();

    /* Without the option the server sends none of it, and a room needs no map. */
    const uint8_t early[] = {MAPS_ROOM_MAP, 0, 0, 0, 1, 0, 1};

    map_packet(early, sizeof early);
    assert(!mp_custom_count() && !mp_custom_room() && mp_custom_ready() && mp_custom_all_ready());

    /* A cut offer, and one with a name that would not fit a line, change nothing. */
    for (size_t cut = 0; cut < size; cut++) {
        map_packet(offer, cut);
        assert(!mp_custom_count());
    }

    offer[62] = '\n';
    map_packet(offer, size);
    assert(!mp_custom_count());
    map_offer(offer);
    offer[52] = 0xFF;
    map_packet(offer, size);
    assert(!mp_custom_count());
    map_offer(offer);
    offer[56] = 50;
    map_packet(offer, size);
    assert(!mp_custom_count());
    map_offer(offer);
    map_packet(offer, size);
    assert(mp_custom_count() == 2 && !strcmp(mp_custom_by_number(2)->name, "Old Docks"));
    assert(mp_custom_at(0)->base == 40 && !mp_custom_at(2) && !mp_custom_by_number(3));

    /* The room plays number 2: the store gets it from this server, with this key and ticket. */
    const uint8_t second[] = {MAPS_ROOM_MAP, 0, 0, 0, 1, 0, 2};

    map_packet(second, sizeof second);
    mp_custom_tick();
    assert(mp_custom_room() == 2 && wanted_map.base == 43 && wanted_map.size == 1000);
    assert(!strcmp(wanted_map.host, "example.org") && !strcmp(wanted_map.key, peer_key));
    assert(wanted_map.digest[0] == 2 && wanted_map.ticket[0] == 0x5A);

    /* Nobody is ready before the map is there: this player, then the other one. */
    map_state = 40;
    assert(!mp_custom_ready() && mp_custom_loading(10) == 40 && mp_custom_loading(20) == 0);
    map_state = RAC3_MAP_READY;
    assert(mp_custom_ready() && mp_custom_loading(10) == -1 && !mp_custom_all_ready());
    const uint8_t failed[] = {MAPS_MEMBER, 0, 0, 0, 20, RAC3_MAP_FAILED};

    map_packet(failed, sizeof failed);
    assert(mp_custom_loading(20) == RAC3_MAP_FAILED && !mp_custom_all_ready());
    const uint8_t has[] = {MAPS_MEMBER, 0, 0, 0, 20, RAC3_MAP_READY};

    map_packet(has, sizeof has - 1);
    assert(!mp_custom_all_ready());
    map_packet(has, sizeof has);
    assert(mp_custom_all_ready());

    /* A new link knows no maps until its offer, and a room that was left needs none. */
    mp_custom_link_opened();
    assert(!mp_custom_count() && !mp_custom_room_map());
    mp_custom_left();
    assert(!mp_custom_room() && !wanted_map.size && mp_custom_ready());
    srv = link;
    room = before;
}

/* A level's data as it comes out of the archives: the ground goes to the port's memory. */
static void custom_map_memory(void) {
    static const gaddr header = 0x10000, level = 0x20000, archive = 0x40000;

    GREF(gaddr, MEMORY_AREAS + 4 * AREA_HEADER) = header;
    GREF(gaddr, MEMORY_AREAS + 4 * AREA_LEVEL) = level;
    GREF(gaddr, MEMORY_AREAS + 4 * AREA_TOP) = 0x50000;
    GREF(gaddr, RAC3_PAL60_MP_BUFFER) = archive + 0x100;

    mp_custom_unpacked(archive, 0x5000, 0x100);
    assert(GREF(gaddr, header + GROUND_START) == 0);
    mp_custom_unpacked(archive, level, 0x100);
    assert(level + GREF(gaddr, header + GROUND_START) == GUEST_PORT_WORLDS);
    mp_custom_unpacked(archive + 0x100, header, 0x100);
    assert(GREF(uint8_t, header) == 1);
    memset(G(header), 0, 64);
    GREF(gaddr, MEMORY_AREAS + 4 * AREA_LEVEL) = 0;
}

static void moderation_frames(void) {
    openrac_transport stream = {0};

    srv.stream = &stream;
    const uint8_t hello[] = {0, 0, 0, 10, 1, 0, 0, 0, 3};
    reader r = {hello, sizeof hello};

    on_frame(PACKET_HELLO, &r);
    int low, high;
    assert(mp_filter_protocol(&low, &high) && !low && high == 3);
    assert(PACKET_ADMIN == 28 && PACKET_SANCTION == 29 && PACKET_REPORT == 31);
    srv.filters = 1;
    srv.login = LOGIN_READY;
    const uint8_t roles[] = {2,  0,  0,   0,   10,  0, 0, 255, 255, 4,   0,   0, 0,
                             20, 15, 255, 255, 255, 0, 0, 3,   'r', 'a', 'c', 1};

    for (size_t n = 0; n < sizeof roles; ++n) {
        assert(!read_roles((reader){roles, n}));
    }

    assert(read_roles((reader){roles, sizeof roles}));
    assert(mp_admin_self() == MP_OWNER && mp_admin_powers(20) == 4095);
    assert(mp_admin_game_mutes());
    const uint8_t timed[] = {11, 0, 0, 0, 60};
    const uint8_t forever[] = {11, 255, 255, 255, 255};
    const uint8_t lifted[] = {11, 0, 0, 0, 0};
    const uint8_t bad_mute[] = {11, 255, 255, 255, 254};
    const uint8_t legacy[] = {MP_MUTE_VOICE, 0, 0, 0, 0, 30, 0, 1, 'A', 0, 1, 'B', 0, 0};

    assert(mp_admin_packet(PACKET_SANCTION, (reader){legacy, sizeof legacy}));
    assert(openrac_voice_mute_seconds(mp_net_host_ms()) == 30);
    assert(mp_admin_packet(PACKET_ADMIN, (reader){timed, sizeof timed}));
    const int64_t until = openrac_online.voice.mute_until;

    assert(mp_admin_packet(PACKET_SANCTION, (reader){legacy, sizeof legacy}));
    mp_notice_clear();
    assert(openrac_voice_mute_seconds(until - 60000) == 60);
    assert(openrac_voice_mute_seconds(until - 1) == 1 && !openrac_voice_mute_seconds(until));
    assert(mp_admin_packet(PACKET_ADMIN, (reader){forever, sizeof forever}));
    assert(!mp_admin_packet(PACKET_ADMIN, (reader){bad_mute, sizeof bad_mute}));
    assert(!mp_admin_packet(PACKET_ADMIN, (reader){lifted, 4}));
    assert(openrac_voice_mute_seconds(until) == -1);
    assert(mp_admin_packet(PACKET_ADMIN, (reader){lifted, sizeof lifted}));
    assert(!openrac_voice_mute_seconds(until));
    admin_pages();
    assert(!mp_admin_powers(10) && !strcmp(mp_report_issuer(), "rac"));
    moderation_fuzz();
    assert(read_roles((reader){roles, sizeof roles}));
    room.in = room.count = 1;
    room.m[0].id = 20;
    mp_net_drop(20, 1, 7, "relay-format");
    mp_net_drop(20, 1, 7, "relay-format");
    assert(
        srv.out_len == 11 && srv.out[4] == PACKET_REPORT && srv.out[5] == 2 && srv.out[9] == 20
        && srv.out[10] == 7
    );
    srv.out_len = 0;
    memset(&room, 0, sizeof room);
    assert(mp_report_player(20, MP_CHEATING, "test", 1));
    assert(
        srv.out[4] == PACKET_REPORT && srv.out[5] == 0 && srv.out[10] == MP_CHEATING
        && srv.out[11] == 1
    );
    srv.out_len = 0;
    assert(!mp_admin_kick(10, 10, "Spam"));
    assert(!mp_admin_chat(20, 3, "Spam"));
    assert(!mp_admin_team(20, 2, "Team balance"));
    assert(!mp_admin_broadcast("hello\nworld"));
    const int minutes[] = {10, 60, 1440, 10080, 43200, 0};

    for (int i = 0; i < 6; ++i) {
        assert(mp_admin_length(i, NULL) == minutes[i]);
        assert(mp_admin_voice(20, minutes[i], mp_admin_reason(i)));
        reader frame = {srv.out + 4, srv.out_len - 4};

        assert(mp_net_rd_u8(&frame) == PACKET_ADMIN && !mp_net_rd_u8(&frame));
        assert(mp_net_rd_u8(&frame) == MP_MUTE_VOICE && mp_net_rd_i32(&frame) == 20);
        assert(mp_net_rd_i32(&frame) == minutes[i]);
        srv.out_len = 0;
    }

    const uint8_t list[] = {1,   0, 0, 0,   1, 0, 0, 0,   42, 0, 1,
                            'A', 0, 1, 'B', 2, 0, 1, '%', 75, 2, 1};

    for (size_t n = 0; n < sizeof list; ++n) {
        assert(!mp_admin_packet(PACKET_ADMIN, (reader){list, n}));
        assert(mp_admin_count(MP_REPORTS, NULL, NULL) < 0);
    }

    assert(mp_admin_packet(PACKET_ADMIN, (reader){list, sizeof list}));
    assert(mp_admin_item(MP_REPORTS, 0)->accuracy == 75);
    assert(mp_admin_item(MP_REPORTS, 0)->id == 42);
    assert(mp_admin_evidence(42) && srv.out[4] == PACKET_ADMIN && srv.out[5] == 10);
    assert(!mp_admin_detail(42));
    srv.out_len = 0;
    const uint8_t detail[43] = {10, 0, 0, 0, 42, 0, 0, 0, 10, 0, 0, 0,
                                20, 0, 0, 0, 3,  9, 1, 0, 5,  0, 1};

    for (size_t n = 0; n < sizeof detail; ++n) {
        assert(!mp_admin_packet(PACKET_ADMIN, (reader){detail, n}));
    }

    assert(mp_admin_packet(PACKET_ADMIN, (reader){detail, sizeof detail}));
    const mp_report_detail* trace = mp_admin_detail(42);

    assert(trace && trace->observer == 10 && trace->subject == 20 && trace->slot == 9);
    assert(trace->samples == 1 && trace->traffic == 1 && trace->traffic_ms[0] == 5);
    /* Two authenticated lines and a full minute of observations, oldest first. */
    uint8_t full[22 + 2 * 18 + 1 + 60 * 20] = {0};

    memcpy(full, detail, 22);
    full[21] = 2;
    const uint8_t chat[] = {0, 0, 3, 232, 0, 12, PACKET_CHAT2, 0, 0, 0, 20, 0, 0, 0, 0, 0, 1, '%'};

    memcpy(full + 22, chat, sizeof chat);
    memcpy(full + 40, chat, sizeof chat);
    full[50] = 10;
    full[52] = 1;
    full[57] = 4;
    full[58] = 60;

    for (int i = 0; i < 60; ++i) {
        uint8_t* sample = full + 59 + i * 20;
        const int age = (60 - i) * 1000;

        sample[0] = (uint8_t)(age >> 8);
        sample[1] = (uint8_t)age;
        sample[3] = 96;
        sample[4] = 1;
        sample[7] = 32;
        sample[8] = i ? 128 : 1;
        sample[9] = i ? 0 : 44;
        sample[10] = 5;
        sample[11] = 255;
        sample[12] = 32;
        sample[13] = 3;
        sample[14] = 128;
        sample[17] = 90;
        sample[18] = 4;
        sample[19] = 2;
    }

    assert(mp_admin_packet(PACKET_ADMIN, (reader){full, sizeof full}));
    assert(!mp_admin_detail(41) && trace->count == 2 && trace->samples == 60);
    assert(trace->chat_ms[0] == 1000 && trace->sender[0] == 20 && !strcmp(trace->chat[0], "%"));
    assert(
        trace->sender[1] == 10 && !strcmp(trace->chat[1], mp_text_quick(openrac_game_language, 4))
    );
    const openrac_report_sample* first = trace->state;

    assert(first->age_ms == 60000 && trace->state[59].age_ms == 1000);
    assert(first->x == 1.5f && first->y == 4 && first->z == 0.5f && first->health == 3);
    assert(
        first->has_health && !first[1].has_health && first->weapon == 5 && first->vehicle == 255
    );
    assert(first->context == 32 && first->flags == 3 && first->ammo_mask == 32768);
    assert(first->interval_ms == 90 && first->damage == 4 && first->damage_weapon == 2);
    /* A late reply for the previous selection cannot replace this report. */
    full[4] = 41;
    assert(mp_admin_packet(PACKET_ADMIN, (reader){full, sizeof full}));
    assert(mp_admin_detail(42) == trace && !mp_admin_detail(41));
    full[4] = 42;
    full[sizeof full - 1] = 16;
    assert(!mp_admin_packet(PACKET_ADMIN, (reader){full, sizeof full}));
    assert(trace->samples == 60 && trace->state[59].damage_weapon == 2);
    /* A server review carries a subject key in the store but no client observations. */
    const uint8_t flag[] = {10, 0, 0, 0, 43, 0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 0, 255, 0, 0, 0};

    assert(mp_admin_evidence(43) && !mp_admin_detail(42));
    assert(mp_admin_packet(PACKET_ADMIN, (reader){flag, sizeof flag}));
    assert(mp_admin_detail(43) && !mp_admin_detail(43)->observer);
    assert(mp_admin_review(42, 1));
    srv.out_len = 0;
    assert(mp_report_player(20, MP_CHEATING, "Note", 1));
    assert(srv.out[4] == PACKET_REPORT && srv.out[10] == MP_CHEATING);
    const uint8_t ban[] = {3,  2,   0,   0,   2,   88,  0,   1,   'A', 0,   1,   'B', 0,
                           11, 'h', 't', 't', 'p', 's', ':', '/', '/', 'x', '.', 'y'};

    for (size_t n = 0; n < sizeof ban; ++n) {
        assert(!mp_admin_packet(PACKET_SANCTION, (reader){ban, n}));
    }

    assert(mp_admin_packet(PACKET_SANCTION, (reader){ban, sizeof ban}));
    mp_filters_reset();
    assert(!mp_admin_self() && !mp_admin_item(MP_REPORTS, 0));
    assert(mp_notice_sanction(0)->closing && mp_notice_sanction(0)->seconds == 600);
    assert(!strcmp(mp_notice_sanction(0)->domain, "x.y"));
    assert(!strcmp(mp_notice_sanction(0)->author, "A"));
    assert(!strcmp(mp_notice_sanction(0)->reason, "B"));
    assert(srv.refusal_text);
    assert(!strcmp(srv.refusal, "Banned for 10 min. Reason: B. By A. Appeal at x.y"));

    /* The length is said in the unit that reads best: seconds, then the words after the action. */
    const struct {
        uint32_t seconds;
        uint8_t flags;
        const char* text;
    } lengths[] =
        {{0, 1, "Chat muted until this game ends. Reason: B. By A."},
         {0xFFFFFFFFu, 0, "Chat muted for ever. Reason: B. By A."},
         {3600, 0, "Chat muted for 60 min. Reason: B. By A."},
         {86400, 0, "Chat muted for 24 hours. Reason: B. By A."},
         {604800, 0, "Chat muted for 7 days. Reason: B. By A."}};

    for (size_t n = 0; n < sizeof lengths / sizeof *lengths; ++n) {
        const uint32_t left = lengths[n].seconds;

        const uint8_t mute[] =
            {1,
             lengths[n].flags,
             (uint8_t)(left >> 24),
             (uint8_t)(left >> 16),
             (uint8_t)(left >> 8),
             (uint8_t)left,
             0,
             1,
             'A',
             0,
             1,
             'B',
             0,
             0};
        assert(mp_admin_packet(PACKET_SANCTION, (reader){mute, sizeof mute}));
        assert(!strcmp(notice, lengths[n].text));
    }

    mp_notice_clear();
    memset(&srv, 0, sizeof srv);
    notice_kind = -1;
    notice[0] = 0;
}

static void city_order(void) {
    lobby.regions_count = 4;

    for (int i = 0; i < 4; ++i) {
        lobby.regions[i] = (net_city){.id = i + 1, .host = "test", .port = 7177};
        probes.results[i] = (city_probe){.id = i + 1,
                                         .host = "test",
                                         .port = 7177,
                                         .ms = i == 0   ? -1
                                               : i == 1 ? 80
                                                        : 25};
    }

    assert(mp_city_sorted(0) == 2 && mp_city_sorted(1) == 3);
    assert(mp_city_sorted(2) == 1 && mp_city_sorted(3) == 0 && mp_city_sorted(4) == -1);
    assert(mp_city_ping(2) == 25 && mp_city_ping(-1) == -1);
    lobby.regions[2].port++;
    assert(mp_city_ping(2) == -1);
    mp_city_open();
    mp_city_open();

    for (int i = 0; i < 1000 && mp_city_measuring(); ++i) {
        usleep(1000);
    }

    assert(!mp_city_measuring() && mp_city_ping(1) == -1);
    memset(&lobby, 0, sizeof lobby);
}

/* Each front-end test runs in a fresh process with the same network and settings fixtures. */
int test_front_records(openrac_transport* stream, const char** reply, const char* sent);

/* Provide the same launcher pipe to the account visibility test. */
int test_front_settings(const char** reply);

/* Use the real packet readers without opening any connection. */
/* The host's bots, with the same globals. */
int test_bots(void);

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "bots")) {
        return test_bots();
    }

    if (argc == 2 && !strcmp(argv[1], "records")) {
        openrac_transport offline = {.socket = -1, .blocked = 1};

        return test_front_records(&offline, &social_answer, social_command);
    }

    if (argc == 2 && !strcmp(argv[1], "settings")) {
        return test_front_settings(&social_answer);
    }

    city_order();
    test_address_limit();
    test_integrity_notice();
    protocol_refusals();
    moderation_frames();
    custom_maps();
    custom_map_memory();
    moderator_role();
    filter_settings();
    policy_packets();
    notices();
    chat_test();
    named_room_test();
    test_a_refusal_says_why_once();
    test_quick_only_shows_presets_sent_as_text();
    int pair[2];

    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    openrac_transport stream = {.socket = pair[0]};

    overlay = 54;
#ifdef RAC3_NTSC
    assert(mp_net_map_players() == 0x2494A0);
    overlay = 55;
    assert(mp_net_map_players() == 0x249420);
#else
    assert(!mp_net_map_players());
#endif
    overlay = 39;
    addresses();
    discovery();
    rules_flow();
    rules_that_fail();
    own_and_hub();
    logins();
    hello(&stream);
    integrity_round();
    burst();
    lifetime();
    units();
    players_pass_units();
    test_match_keyboard();
    test_chat_return();
    admission();
    early_replacement();
    initial_roster();
    admission_fields();
    shared_team();
    pending_edits();
    account_names();
    sent_names();
    join_errors();
    load_controls();
    timing();
    news_records();
    test_advert_fields();
    staging_edits();
    late_hero();
    migration();
    staging_host_left();
    away_state();
    snapshot();
    wide_results();
    lobby_selection();
    relay_authority();
    offline_player();
    state_sends();
    state_receive();
    state_repeats();
    event_copies();
    repeat_limits();
    repeat_parts();
    relay_limits();
    retry_write(&stream);
    backpressure();
    mp_net_link_flush(&srv);
    heartbeat(pair[1]);
    mp_net_link_close(&srv);
    close(pair[1]);
    reconnect_test();
    replay_test();
    away_sender();
    broken_copies();
    late_events();
    early_generation();
    swapped_seats();
    unresolved_test();
    match_test();
    browser_test();
    puts("rac3 network core passed");

    return 0;
}
