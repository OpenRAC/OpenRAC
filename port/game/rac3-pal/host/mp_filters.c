/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Private room policy, the city password exchange and server-issued chat
 * receipts. These are control frames, independent of DME map loading.
 */
#include "mp_net_internal.h"
#include "openrac/game_host.h"
#include "openrac/player_login.h"

typedef struct {
    int32_t session;
    unsigned actions;
    char key[65];
} policy_member;

static policy_member peers[32];
static char blocks[MP_POLICY_KEYS][65], allowed[MP_POLICY_KEYS][65];
static int nblocks, nallowed;
static unsigned filter_generation = 1;

typedef struct {
    int32_t sender, message;
    int64_t received;
    uint8_t proof[40];
} chat_receipt;

static chat_receipt pending_line, displayed[64];
static unsigned next_line;

enum {
    ACTION_KICK,
    ACTION_MUTE_CHAT,
    ACTION_MUTE_VOICE,
    ACTION_BAN_KEY,
    ACTION_BAN_DEVICE,
    ACTION_BAN_PREFIX,
    ACTION_REPORT,
    ACTION_GRANT,
    ACTION_REVOKE,
    ACTION_BLOCK,
    ACTION_ALLOW,
    ACTION_COUNT
};

int mp_filters_count(void) {
    return ACTION_COUNT;
}

static int key_index(char keys[][65], int count, const char* key) {
    for (int i = 0; i < count; ++i) {
        if (!strcmp(keys[i], key)) {
            return i;
        }
    }
    return -1;
}

static int toggle_key(char keys[][65], int* count, const char* key) {
    const int i = key_index(keys, *count, key);
    if (i >= 0) {
        --*count;
        if (i != *count) {
            memcpy(keys[i], keys[*count], 65);
        }
    } else if (*count < MP_POLICY_KEYS) {
        memcpy(keys[(*count)++], key, 65);
    } else {
        return 0;
    }
    return 1;
}

int mp_filters_secure(void) {
    return srv.stream && srv.filters && srv.login == LOGIN_READY
           && openrac_transport_secure(srv.stream);
}

const mp_listing* mp_filters_listing(int32_t world) {
    for (int i = 0; i < lobby.games_count; ++i) {
        if (lobby.games[i].world == world && lobby.games[i].policy.revision) {
            return &lobby.games[i].policy;
        }
    }
    return NULL;
}

/* The host's root is public. Never put the local block list in a LIST request. */
static int platform_bit(void) {
    const int platform = openrac_online.filters.platform;
    return (unsigned)platform < 5 ? 1 << platform : 0;
}

static int input_bit(void) {
    const int input = openrac_online.input;
    return (unsigned)input < 6 ? 1 << input : 0;
}

int mp_filters_show(const mp_listing* policy, int capacity) {
    return key_index(blocks, nblocks, policy->host_key) < 0
           && (!openrac_online.filters.available
               || (capacity <= mp_net_max_players() && !(policy->flags & (MP_FULL | MP_LOCKED))
                   && !policy->phase && (policy->platforms & platform_bit())
                   && (policy->inputs & input_bit())))
           && (!openrac_online.filters.voice || (policy->flags & MP_VOICE));
}

static void send_keys(char keys[][65], int count) {
    mp_net_srv_u8(count);
    for (int i = 0; i < count; ++i) {
        mp_net_srv_text(keys[i]);
    }
}

/* The game server this console is on, as an invitation names it: "host:port", "[v6]:port" for an
 * IPv6 literal, lowercase hex for the launcher's pipe (letters, digits and spaces only). 0 when
 * there is none or it would not fit the pipe's 430 bytes beside a command and a code. */
static int server_endpoint(char* hex, size_t size) {
    const char* host = net_login.host;
    int port = atoi(net_login.port);
    if (!net_login.direct) {
        if (net_login.region < 0 || net_login.region >= lobby.regions_count) {
            return 0;
        }
        const net_city* city = &lobby.regions[net_login.region];
        host = city->host[0] ? city->host : net_login.host;
        port = city->port;
    }
    char text[200];
    const int n = snprintf(text, sizeof text, strchr(host, ':') ? "[%s]:%d" : "%s:%d", host, port);
    if (n <= 0 || (size_t)n >= sizeof text || (size_t)n * 2 + 1 > size || !host[0] || port <= 0) {
        return 0;
    }
    for (int i = 0; i < n; i++) {
        snprintf(hex + 2 * i, 3, "%02x", (unsigned char)text[i]);
    }
    return 1;
}

/* Room codes compare without case (the launcher's pipe and the listing may differ). */
static int same_code(const char* a, const char* b) {
    for (;; a++, b++) {
        const int x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a;
        const int y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;
        if (x != y) {
            return 0;
        }
        if (!x) {
            return 1;
        }
    }
}

/* A room code: 1 to 32 letters and digits, as the game and the launcher's pipe take it. */
static int room_code(const char* code) {
    const size_t n = code ? strlen(code) : 0;
    if (!n || n > 32) {
        return 0;
    }
    for (size_t i = 0; i < n; ++i) {
        const char c = code[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
            return 0;
        }
    }
    return 1;
}

/* Without the launcher (a test run), the file OPENRAC_RAC3_MP_INVITATION names, its first line
 * "host:port [CODE]", stands in for an invitation the player opened: the same answers the launcher
 * would give. It is read at each ask, so a script can write it once the room exists. It grants
 * nothing the room code does not: the server applies the same admission checks to both routes. */
static int test_invitation(const char* command, const char* endpoint, char* answer, size_t size) {
    const char* path = openrac_env_string("OPENRAC_RAC3_MP_INVITATION");
    if (!path || !path[0] || openrac_env_string("OPENRAC_SIGNER")) {
        return 0;
    }
    char line[256] = "", address[200] = "", code[33] = "", hex[400] = "";
    FILE* file = fopen(path, "r");
    if (file) {
        if (!fgets(line, sizeof line, file)) {
            line[0] = 0;
        }
        fclose(file);
    }
    sscanf(line, "%199s %32s", address, code);
    for (size_t i = 0; address[i] && 2 * i + 2 < sizeof hex; i++) {
        snprintf(hex + 2 * i, 3, "%02x", (unsigned char)address[i]);
    }
    const int here = !strcmp(hex, endpoint);
    if (!strncmp(command, "invited ", 8)) {
        char asked[33] = "";
        sscanf(command + 8, "%32s", asked);
        snprintf(answer, size, "%d", here && code[0] && same_code(asked, code));
    } else {
        snprintf(answer, size, "%s", here ? code : "");
    }
    return 1;
}

static int ask_launcher(const char* command, const char* endpoint, char* answer, size_t size) {
    return test_invitation(command, endpoint, answer, size)
           || openrac_player_social(command, answer, size);
}

/* A room code that an invitation the player opened in the launcher names, for this very game
 * server (the launcher selected the invitation's endpoint first, and checks it again here): JOIN2
 * route 2. The launcher drops invitations after ten minutes. The server applies the same
 * admission checks to every route. */
static int invited(const char* code) {
    char command[448], answer[8], endpoint[400];
    if (!room_code(code) || !server_endpoint(endpoint, sizeof endpoint)) {
        return 0;
    }
    snprintf(command, sizeof command, "invited %s %s", code, endpoint);
    return ask_launcher(command, endpoint, answer, sizeof answer) && !strcmp(answer, "1");
}

/* The room code of the invitation the player opened in the launcher, while it is unexpired and
 * names this game server and a code ("" for none: an invitation to a server alone opens its
 * lobby). Asked at most every few seconds while a game list is shown. */
const char* mp_filters_invitation(void) {
    static char code[33];
    static int64_t asked_ms;
    static int32_t asked_session;
    const int64_t now = mp_net_host_ms();
    if (asked_ms && asked_session == srv.session && now - asked_ms < 5000) {
        return code;
    }
    asked_ms = now ? now : 1;
    asked_session = srv.session;
    code[0] = 0;
    char command[448], answer[40], endpoint[400];
    if (srv.login == LOGIN_READY && server_endpoint(endpoint, sizeof endpoint)) {
        snprintf(command, sizeof command, "invitation %s", endpoint);
        if (ask_launcher(command, endpoint, answer, sizeof answer) && room_code(answer)) {
            snprintf(code, sizeof code, "%s", answer);
        }
    }
    return code;
}

/* The world of the listed game whose room code is `code`, -1 for none. */
int32_t mp_filters_code_world(const char* code) {
    for (int i = 0; code && code[0] && i < lobby.games_count; i++) {
        if (same_code(lobby.games[i].code, code)) {
            return lobby.games[i].world;
        }
    }
    return -1;
}

/* func_L39_006D3A30 fills +0x78. func_L39_006D34D8 fills +0x30.
 * A password must never fall back to creating or joining a public v1 room. */
int mp_filters_admit(int op, const char* label, int locals) {
    const int create = op == PARTY_CREATE;
    static int32_t trusted_session;
    const char* trusted_test = openrac_env_string("OPENRAC_RAC3_MP_HOST_TRUSTED");
    if (create && trusted_session != srv.session && trusted_test && trusted_test[0]
        && strcmp(trusted_test, "0")) {
        /* A test run's host: the trusted-only switch starts on once per sign-in. */
        trusted_session = srv.session;
        openrac_online.filters.trusted = 1;
    }
    uint8_t* field = create ? lobby.create_req + 0x78 : lobby.join_req + 0x30;
    char secret[33];
    mp_password_read(secret, field);
    memset(field, 0, MP_PASSWORD_BYTES);
    if (!mp_filters_secure()
        && (secret[0]
            || (create
                && (nblocks || nallowed || openrac_online.filters.same_input
                    || openrac_online.filters.same_platform || openrac_online.filters.hidden
                    || openrac_online.filters.trusted)))) {
        if (create) {
            mp_net_lobby_reply_create_failed();
        } else {
            mp_net_lobby_reply_join(M_INVALID_PASSWORD, get32(lobby.join_req + 0x28));
        }
        return 1;
    }
    if (!srv.filters) {
        return 0;
    }
    /* JOIN2's route: FIND 1, an invitation the player opened in the launcher 2, a code 0. */
    const int route = create ? -1 : op == PARTY_FIND ? 1 : invited(label) ? 2 : 0;
    lobby.create_trusted = create && openrac_online.filters.trusted;
    mp_net_srv_begin(PACKET_PARTY, create ? PARTY_CREATE2 : PARTY_JOIN2);
    mp_net_srv_u8(MP_POLICY_VERSION);
    mp_net_srv_text(NET_FAMILY);
    mp_net_srv_u8(locals);
    if (create) {
        mp_net_srv_u8(lobby.own.max_players);
        mp_net_srv_text(label);
        mp_net_srv_u8(
            (openrac_game_option("game_voice", 0) ? MP_VOICE : 0)
            | (openrac_online.filters.hidden ? MP_HIDDEN : 0)
            | (openrac_online.filters.trusted ? MP_TRUSTED : 0)
        );
        mp_net_srv_u8(openrac_online.filters.same_platform ? platform_bit() : 31);
        mp_net_srv_u8(openrac_online.filters.same_input ? input_bit() : 63);
        send_keys(blocks, nblocks);
        send_keys(allowed, nallowed);
    } else {
        mp_net_srv_u8(route);
        mp_net_srv_text(op == PARTY_FIND ? "" : label);
        mp_net_srv_i32(op == PARTY_FIND ? 0 : lobby.join_revision);
    }
    mp_net_srv_text(op == PARTY_FIND ? "" : secret);
    mp_net_srv_end();
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: admission2 session=%d op=%d locals=%d locked=%d trusted=%d route=%d\n",
            srv.session,
            op,
            locals,
            !!secret[0],
            create && openrac_online.filters.trusted,
            route
        );
    }
    return 1;
}

/* func_L39_006DA680 may send the channel password or auto-select a city.
 * The latter uses the same masked keyboard as the original Join Game screen. */
int mp_filters_prompt(void) {
    return mp_filters_secure() && srv.locked && !srv.unlocking ? srv.session : 0;
}

/* The modal keyboard can pump a disconnect or city switch. Even a repeated
 * session number in another region cannot receive the previous city's secret. */
unsigned mp_filters_keyboard_begin(void) {
    if (!mp_filters_prompt()) {
        return 0;
    }
    srv.unlocking = 2;
    return filter_generation;
}

void mp_filters_keyboard_end(unsigned token, const char* password) {
    if (token && filter_generation == token && srv.unlocking == 2) {
        srv.unlocking = 0;
        mp_filters_unlock(srv.session, password);
    }
}

void mp_filters_unlock(int32_t session, const char* password) {
    if (session != srv.session || srv.unlocking || !mp_filters_secure()) {
        return;
    }
    if (!password[0] && srv.locked) {
        srv.unlocking = -1;
        mp_net_lobby_reply_channel(M_INVALID_PASSWORD);
        mp_net_lobby_give_up(1);
        return;
    }
    srv.unlocking = 1;
    lobby.channel_ms = mp_net_host_ms();
    mp_net_srv_begin(PACKET_PARTY, PARTY_CHANNEL2);
    mp_net_srv_u8(MP_POLICY_VERSION);
    mp_net_srv_text(password);
    mp_net_srv_end();
}

static const policy_member* find_peer(int32_t id) {
    for (int i = 0; i < 32; ++i) {
        if (peers[i].session == id && id > 0) {
            return &peers[i];
        }
    }
    return NULL;
}

unsigned mp_filters_actions(int32_t session) {
    const policy_member* p = find_peer(session);
    if (!p || session == srv.session || !mp_filters_secure()) {
        return 0;
    }
    return p->actions | (p->key[0] ? (1u << ACTION_BLOCK) | (1u << ACTION_ALLOW) : 0);
}

const char* mp_filters_label(int32_t session, int action) {
    static const char* const labels[] =
        {"Kick player",
         "Mute chat for 1 hour",
         "Mute voice for 1 hour",
         "Ban player for 1 day",
         "Ban device for 1 day",
         "Ban network for 1 day",
         "Report recent activity",
         "Grant server admin",
         "Revoke server admin",
         "Block as host",
         "Allow in my games"};
    if ((unsigned)action >= ACTION_COUNT || !(mp_filters_actions(session) & (1u << action))) {
        return NULL;
    }
    const char* key = find_peer(session)->key;
    if (action == ACTION_BLOCK && key_index(blocks, nblocks, key) >= 0) {
        return "Unblock as host";
    }
    if (action == ACTION_ALLOW && key_index(allowed, nallowed, key) >= 0) {
        return "Remove from allow list";
    }
    return labels[action];
}

/* func_L39_006C1730 first asks the server to remove this console. A server
 * predating KICK needs the original local settings transition instead. */
int mp_filters_kick(int32_t session) {
    if (!srv.stream) {
        return 0;
    }
    if (!(srv.features & FEATURE_KICK)) {
        return -1;
    }
    if (mp_filters_secure()) {
        return mp_filters_action(session, ACTION_KICK);
    }
    if (session <= 0 || session == srv.session || !room.in || srv.session != room.host) {
        return 0;
    }
    mp_net_srv_begin(PACKET_PARTY, PARTY_KICK);
    mp_net_srv_i32(session);
    mp_net_srv_end();
    return 1;
}

/* Leave time in the region's two-minute ledger for the return trip. */
static int reportable(const chat_receipt* line, int32_t session, int64_t now) {
    return line->sender == session && now - line->received < 115000;
}

int mp_filters_action(int32_t session, int action) {
    if (!mp_filters_label(session, action)) {
        return 0;
    }
    if (action == ACTION_BLOCK || action == ACTION_ALLOW) {
        const char* key = find_peer(session)->key;
        return action == ACTION_BLOCK ? toggle_key(blocks, &nblocks, key)
                                      : toggle_key(allowed, &nallowed, key);
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: action session=%d target=%d op=%d\n", srv.session, session, action
        );
    }
    mp_net_srv_begin(PACKET_PARTY, PARTY_ACTION);
    mp_net_srv_u8(action);
    mp_net_srv_i32(session);
    mp_net_srv_i32(action >= ACTION_BAN_KEY && action <= ACTION_BAN_PREFIX ? 86400 : 3600);
    mp_net_srv_text(action == ACTION_REPORT ? "Player report" : "Player conduct");
    if (action == ACTION_REPORT) {
        const int64_t now = mp_net_host_ms();
        int count = 0;
        for (unsigned i = 0; i < 64 && count < 20; ++i) {
            if (reportable(&displayed[(next_line - 1 - i) % 64], session, now)) {
                ++count;
            }
        }
        mp_net_srv_u8(count);
        for (unsigned i = 0; i < 64 && count; ++i) {
            const chat_receipt* line = &displayed[(next_line - 1 - i) % 64];
            if (reportable(line, session, now)) {
                mp_net_srv_bytes(line->proof, sizeof line->proof);
                --count;
            }
        }
    }
    mp_net_srv_end();
    return 1;
}

void mp_filters_delivered(int32_t sender, int32_t message) {
    if (sender > 0 && pending_line.sender == sender && pending_line.message == message) {
        displayed[next_line++ % 64] = pending_line;
    }
    pending_line.sender = 0;
}

void mp_filters_logout(void) {
    nblocks = nallowed = 0;
    openrac_online.filters.hidden = openrac_online.filters.trusted = 0;
    openrac_online.filters.same_platform = openrac_online.filters.same_input = 0;
    memset(blocks, 0, sizeof blocks);
    memset(allowed, 0, sizeof allowed);
    mp_filters_reset();
}

void mp_filters_reset(void) {
    if (!++filter_generation) {
        filter_generation = 1;
    }
    openrac_online.filters.selected = 0;
    openrac_online.filters.action = -1;
    memset(peers, 0, sizeof peers);
    memset(displayed, 0, sizeof displayed);
    pending_line.sender = 0;
    next_line = 0;
}

/* Validate all rows before replacing the last good browser snapshot. */
static int skip_string(reader* r, size_t limit) {
    if (r->n < 2) {
        return 0;
    }
    const size_t n = (size_t)mp_net_rd_u16(r);
    if (n == 0xFFFF) {
        return 1;
    }
    if (n > limit || r->n < n || memchr(r->p, 0, n)) {
        return 0;
    }
    r->p += n;
    r->n -= n;
    return 1;
}

int mp_filters_validate(reader r) {
    if (r.n < 2 || mp_net_rd_u8(&r) != MP_POLICY_VERSION) {
        return 0;
    }
    int count = mp_net_rd_u8(&r);
    while (count--) {
        if (r.n < 8 || r.p[0] || r.p[1] != 6) {
            return 0;
        }
        for (int i = 2; i < 8; ++i) {
            const uint8_t c = r.p[i];
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
                return 0;
            }
        }
        if (!skip_string(&r, 6) || !skip_string(&r, 128) || r.n < 2) {
            return 0;
        }
        const int players = mp_net_rd_u8(&r);
        const int capacity = mp_net_rd_u8(&r);
        if (!players || capacity < players || capacity > 24 || !skip_string(&r, 128) || r.n < 2) {
            return 0;
        }
        const size_t n = (size_t)mp_net_rd_u16(&r);
        if (n > 512 || n > r.n) {
            return 0;
        }
        r.p += n;
        r.n -= n;
        mp_listing policy;
        const size_t used = mp_listing_read(&policy, r.p, r.n);
        if (!used || players + policy.reserved > capacity) {
            return 0;
        }
        r.p += used;
        r.n -= used;
    }
    return r.n == 0;
}

static int read_roles(reader r) {
    policy_member next[32] = {0};
    if (!r.n) {
        return 0;
    }
    const int n = mp_net_rd_u8(&r);
    if (n > 32) {
        return 0;
    }
    for (int i = 0; i < n; ++i) {
        if (r.n < 8) {
            return 0;
        }
        next[i].session = mp_net_rd_i32(&r);
        for (int j = 0; j < i; ++j) {
            if (next[i].session == next[j].session) {
                return 0;
            }
        }
        next[i].actions = (unsigned)mp_net_rd_u16(&r);
        if (next[i].session < 1 || next[i].actions > 511) {
            return 0;
        }
        reader check = r;
        if (!skip_string(&check, 64)) {
            return 0;
        }
        mp_net_rd_text(&r, next[i].key, sizeof next[i].key);
        if (next[i].key[0]
            && (strlen(next[i].key) != 64 || strspn(next[i].key, "0123456789abcdef") != 64)) {
            return 0;
        }
    }
    if (r.n) {
        return 0;
    }
    memcpy(peers, next, sizeof peers);
    /* Discard confirmation if its target left or lost eligibility while the menu was open. */
    const int32_t selected = openrac_online.filters.selected;
    const int action = openrac_online.filters.action;
    if (selected
        && (!find_peer(selected) || (action >= 0 && !mp_filters_label(selected, action)))) {
        openrac_online.filters.selected = 0;
        openrac_online.filters.action = -1;
    }
    return 1;
}

void mp_filters_packet(int op, reader r) {
    if (!srv.filters) {
        return;
    }
    if (op == PARTY_RESERVED && r.n == 8 && lobby.join_waiting) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_RESERVED);
        mp_net_srv_u8(MP_POLICY_VERSION);
        mp_net_srv_bytes(r.p, 8);
        mp_net_srv_end();
    } else if (op == PARTY_CHANNEL2 && r.n == 1 && srv.unlocking == 1) {
        const int error = mp_net_rd_u8(&r) - 1;
        if (mp_net_log()) {
            rac3_mp_log("[info] rac3: channel session=%d result=%d\n", srv.session, error + 1);
        }
        srv.unlocking = error < 0 ? 0 : -1;
        if (error < 0) {
            srv.locked = 0;
            mp_net_lobby_reply_channel(M_SUCCESS);
            mp_net_lobby_ready();
        } else {
            mp_net_lobby_reply_channel(
                error == ERROR_ROOM_PASSWORD ? M_INVALID_PASSWORD : M_SERVER_ERROR
            );
            rac3_mp_ui_join_error(error == ERROR_ROOM_PASSWORD ? 0x0A : 1);
            mp_net_lobby_give_up(1);
        }
    } else if (op == PARTY_EVIDENCE && r.n == 48) {
        pending_line.received = mp_net_host_ms();
        pending_line.sender = mp_net_rd_i32(&r);
        pending_line.message = mp_net_rd_i32(&r);
        memcpy(pending_line.proof, r.p, 40);
    } else if (op == PARTY_ROLES && read_roles(r)) {
        return;
    } else if (op == PARTY_RECEIPT && r.n == 2 && r.p[0] <= ACTION_REVOKE && r.p[1] <= 1) {
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: action session=%d op=%d accepted=%d\n", srv.session, r.p[0], r.p[1]
            );
        }
        rac3_mp_ui_action_result(r.p[1]);
    } else {
        mp_net_drop(srv.session, op, -1, "policy-frame");
    }
}
