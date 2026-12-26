/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Private room policy, the city password exchange and server-issued chat
 * receipts. These are control frames, independent of DME map loading.
 */
#include "mp_admin.h"
#include "mp_custom_map.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_text.h"
#include "openrac/game_host.h"
#include "openrac/player_login.h"
#include "openrac/social.h"

#ifndef _WIN32
#include <pthread.h>
#endif

/* Workers see only a copy of the destinations. Keep the previous results while refreshing. */
typedef struct {
    int32_t id;
    int port, ms;
    char host[255];
} city_probe;

static struct {
    city_probe jobs[NET_CITIES], results[NET_CITIES];
    int count, next, workers;
    unsigned generation;
} probes;

#ifdef _WIN32
static SRWLOCK probe_lock = SRWLOCK_INIT;
#define PROBE_LOCK() AcquireSRWLockExclusive(&probe_lock)
#define PROBE_UNLOCK() ReleaseSRWLockExclusive(&probe_lock)

static DWORD WINAPI probe_worker(void* unused)
#else
static pthread_mutex_t probe_lock = PTHREAD_MUTEX_INITIALIZER;
#define PROBE_LOCK() pthread_mutex_lock(&probe_lock)
#define PROBE_UNLOCK() pthread_mutex_unlock(&probe_lock)

static void* probe_worker(void* unused)
#endif
{
    (void)unused;
    PROBE_LOCK();

    while (probes.next < probes.count) {
        const int i = probes.next++;
        const unsigned generation = probes.generation;
        const city_probe job = probes.jobs[i];
        PROBE_UNLOCK();
        char port[16];
        snprintf(port, sizeof port, "%d", job.port);
        openrac_ticket* ticket = NULL;
        const int64_t start = mp_net_host_ms();
        openrac_transport* link = openrac_transport_connect(job.host, port, 1000, NULL, &ticket);
        const int64_t ms = mp_net_host_ms() - start;
        const int reached = link != NULL;

        if (link) {
            openrac_transport_close(link);
        }

        PROBE_LOCK();

        if (generation == probes.generation) {
            probes.jobs[i].ms = !reached || ms > 65534 ? -1 : ms < 1 ? 1 : (int)ms;
        }
    }

    if (--probes.workers == 0) {
        memcpy(probes.results, probes.jobs, sizeof probes.results);
    }

    PROBE_UNLOCK();
    return 0;
}

static const char* probe_host(const net_city* city) {
    return city->host[0] ? city->host : net_login.host;
}

void mp_city_open(void) {
    PROBE_LOCK();
    ++probes.generation;
    probes.next = probes.count = 0;
    memset(probes.jobs, 0, sizeof probes.jobs);

    for (int i = 0; i < lobby.regions_count && i < NET_CITIES; ++i) {
        const net_city* city = &lobby.regions[i];

        if (city->id <= 0 || city->port < 1 || city->port > 65535 || !*probe_host(city)) {
            continue;
        }

        city_probe* job = &probes.jobs[probes.count++];

        job->id = city->id;
        job->port = city->port;
        job->ms = -1;
        snprintf(job->host, sizeof job->host, "%s", probe_host(city));
    }

    while (probes.workers < 4 && probes.workers < probes.count) {
#ifdef _WIN32
        HANDLE worker = CreateThread(NULL, 0, probe_worker, NULL, 0, NULL);

        if (!worker) {
            break;
        }

        CloseHandle(worker);
#else
        pthread_t worker;

        if (pthread_create(&worker, NULL, probe_worker, NULL)) {
            break;
        }

        pthread_detach(worker);
#endif
        ++probes.workers;
    }

    PROBE_UNLOCK();
}

int mp_city_measuring(void) {
    PROBE_LOCK();
    const int running = probes.workers > 0;

    PROBE_UNLOCK();
    return running;
}

static int measured_city(int index) {
    const net_city* city = &lobby.regions[index];

    for (int i = 0; i < NET_CITIES; ++i) {
        const city_probe* r = &probes.results[i];

        if (r->id > 0 && r->id == city->id && r->port == city->port
            && !strcmp(r->host, probe_host(city))) {
            return r->ms;
        }
    }

    return -1;
}

int mp_city_ping(int index) {
    PROBE_LOCK();
    const int ms =
        index >= 0 && index < lobby.regions_count && index < NET_CITIES ? measured_city(index) : -1;
    PROBE_UNLOCK();

    return ms;
}

int mp_city_sorted(int row) {
    int order[NET_CITIES], times[NET_CITIES];

    if (row < 0 || row >= lobby.regions_count || lobby.regions_count > NET_CITIES) {
        return -1;
    }

    PROBE_LOCK();

    for (int i = 0; i < lobby.regions_count; ++i) {
        const int ms = measured_city(i);

        times[i] = ms < 0 ? 65535 : ms;
        int j = i;

        while (j && times[order[j - 1]] > times[i]) {
            order[j] = order[j - 1];
            --j;
        }

        order[j] = i;
    }

    PROBE_UNLOCK();

    return order[row];
}

typedef struct {
    int32_t session;
    unsigned actions;
    int role;
    char key[65];
} policy_member;

static policy_member peers[64];
static int creator_mutes;
static char issuer[65];
static char blocks[MP_POLICY_KEYS][65], allowed[MP_POLICY_KEYS][65];
static char profile[MP_POLICY_KEYS][65];
static int nprofile;
static int nblocks, nallowed;
static unsigned filter_generation = 1;

typedef struct {
    int32_t sender, message;
    int64_t received;
    uint8_t proof[40], raw[512];
    int length;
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

/* Read settings through the same store as the Multiplayer tab. */
static void option_key(char key[40], int host, int row) {
    snprintf(key, 40, "game_%s_filter_%d", host ? "host" : "list", row);
}

int mp_filter_count(int host) {
    (void)host;
    return MP_FILTER_COUNT;
}

const char* mp_filter_name(int host, int row) {
    static const char* const labels[] =
        {"Input",
         "Windows",
         "Linux",
         "macOS",
         "Android",
         "Other platforms",
         "Highest ping",
         "Trusted only",
         "Voice",
         "Blocked players",
         "Hide locked",
         "Hide full",
         "Joinable only"};

    if (host && row == MP_FILTER_LOCKED) {
        return "Hidden game";
    }

    if (host && row == MP_FILTER_FULL) {
        return "Remove idle players";
    }

    if (host && row == MP_FILTER_LATE) {
        return "Join during a match";
    }

    return (unsigned)row < (unsigned)mp_filter_count(host) ? labels[row] : NULL;
}

/* Menu labels and millisecond limits use the same order. */
static const int limits[] = {0, 50, 75, 100, 125, 150, 200, 250, 300, 400, 500};

const char* mp_filter_value(int host, int row, int choice) {
    static const char* const inputs[] =
        {"All", "Pads and touch", "Keyboard and mouse only", "Pads only", "Touch only"};
    static const char* const ping[] =
        {"Any",
         "50 ms",
         "75 ms",
         "100 ms",
         "125 ms",
         "150 ms",
         "200 ms",
         "250 ms",
         "300 ms",
         "400 ms",
         "500 ms"};
    static const char* const voice[] = {"Off", "On", "Team only"};

    if (!mp_filter_name(host, row) || choice < 0) {
        return NULL;
    }

    if (row == MP_FILTER_INPUT) {
        return choice < (host ? 3 : 5) ? inputs[choice] : NULL;
    }

    if (row == MP_FILTER_PING) {
        return (size_t)choice < sizeof limits / sizeof *limits ? ping[choice] : NULL;
    }

    if (row == MP_FILTER_VOICE && host) {
        return choice < 3 ? voice[choice] : NULL;
    }

    if (choice > 1) {
        return NULL;
    }

    if (row == MP_FILTER_BLOCKS) {
        return choice ? (host ? "Keep out" : "Hide games") : "Allow";
    }

    if (!host && row == MP_FILTER_VOICE) {
        return choice ? "On only" : "Any";
    }

    return choice ? "Yes" : "No";
}

int mp_filter_choice(int host, int row) {
    if (!mp_filter_name(host, row)) {
        return -1;
    }

    char key[40];

    option_key(key, host, row);
    int fallback = (row >= MP_FILTER_WINDOWS && row <= MP_FILTER_OTHER) || row == MP_FILTER_BLOCKS;

    if (host && row == MP_FILTER_VOICE) {
        fallback = !!openrac_game_option("game_voice", 0);
    }

    /* A match takes new players unless its host turned that off. */
    if (host && row == MP_FILTER_LATE) {
        fallback = 1;
    }

    const int current = openrac_game_option(key, fallback);

    return mp_filter_value(host, row, current) ? current : fallback;
}

int mp_filter_platforms(int host) {
    int mask = 0;

    for (int i = 0; i < 5; i++) {
        mask |= mp_filter_choice(host, MP_FILTER_WINDOWS + i) << i;
    }

    return mask ? mask : 31;
}

int mp_filter_ping(int host) {
    return limits[mp_filter_choice(host, MP_FILTER_PING)];
}

int mp_filter_step(int host, int row, int by) {
    int choice = mp_filter_choice(host, row);

    if (choice < 0 || !by) {
        return 0;
    }

    if (choice && row >= MP_FILTER_WINDOWS && row <= MP_FILTER_OTHER
        && mp_filter_platforms(host) == (1 << (row - MP_FILTER_WINDOWS))) {
        return 0;
    }

    int count = 1;

    while (mp_filter_value(host, row, count)) {
        count++;
    }

    char key[40];

    option_key(key, host, row);
    choice = (choice + count + (by > 0 ? 1 : -1)) % count;
    openrac_game_set_option(key, choice);

    return 1;
}

int mp_filter_protocol(int* lower, int* upper) {
    if (!srv.admin || !lower || !upper) {
        return 0;
    }

    *lower = srv.protocol_min;
    *upper = srv.protocol_max;

    return 1;
}

/* Replace the private snapshot only when every key is well formed. */
int mp_filters_profile(const char (*keys)[65], int count) {
    if ((unsigned)count > MP_POLICY_KEYS || (count && !keys)) {
        return 0;
    }

    for (int i = 0; i < count; ++i) {
        if (keys[i][64] || strspn(keys[i], "0123456789abcdef") != 64) {
            return 0;
        }
    }

    memset(profile, 0, sizeof profile);

    if (count) {
        memcpy(profile, keys, (size_t)count * sizeof *profile);
    }

    nprofile = count;

    return 1;
}

void mp_filters_refresh_blocks(void) {
    char answer[MP_POLICY_KEYS * 65 + 1];

    if (!openrac_player_social("blockKeys", answer, sizeof answer)) {
        return;
    }

    char keys[MP_POLICY_KEYS][65];
    size_t n = strlen(answer);

    if (!n) {
        mp_filters_profile(NULL, 0);
        return;
    }

    if (n % 65 != 64) {
        return;
    }

    for (size_t i = 0; i < n; i += 65) {
        if (i && answer[i - 1] != ',') {
            return;
        }

        memcpy(keys[i / 65], answer + i, 64);
        keys[i / 65][64] = 0;
    }

    mp_filters_profile(keys, (int)((n + 1) / 65));
}

int mp_filters_secure(void) {
    return srv.stream && srv.filters && srv.login == LOGIN_READY
           && openrac_transport_secure(srv.stream);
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

/* Give the server's reason first. Older listings have only the public masks. */
static const char* denial(const mp_listing* policy, int capacity) {
    static const char* const reasons[] =
        {"",
         "Trusted players only.",
         "Platform not allowed.",
         "Switch input devices.",
         "Measuring ping.",
         "Ping too high.",
         "Different game version.",
         "Too many players for this game version."};

    if (policy->denial) {
        return reasons[policy->denial];
    }

    if (policy->flags & MP_FULL) {
        return "Game full.";
    }

    if (policy->phase && !(policy->flags & MP_OPEN_MATCH)) {
        return "Match already started.";
    }

    if (capacity > mp_net_max_players()) {
        return reasons[7];
    }

    if (!(policy->platforms & platform_bit())) {
        return reasons[2];
    }

    return (policy->inputs & input_bit()) ? "" : reasons[3];
}

const char* mp_filter_reason(int32_t world) {
    for (int i = 0; i < lobby.games_count; ++i) {
        const listed_game* g = lobby.games + i;

        if (g->world == world) {
            return g->policy.revision ? denial(&g->policy, g->max) : "";
        }
    }

    return "Game not available.";
}

int mp_filter_joinable(int32_t world) {
    return !*mp_filter_reason(world);
}

/* A private card never satisfies a specific device filter. */
int mp_filters_show(const mp_listing* policy, int capacity) {
    const int platforms = mp_filter_platforms(0);
    const int inputs = mp_filter_inputs(mp_filter_choice(0, MP_FILTER_INPUT));
    const int max = mp_filter_ping(0);

    if ((platforms != 31
         && (policy->host_platform < 0 || !(platforms & (1 << policy->host_platform))))
        || (inputs != 63 && (policy->host_input < 0 || !(inputs & (1 << policy->host_input))))
        || (max && (policy->latency_ms < 0 || policy->latency_ms > max))) {
        return 0;
    }

    if (mp_filter_choice(0, MP_FILTER_BLOCKS)
        && (key_index(blocks, nblocks, policy->host_key) >= 0
            || key_index(profile, nprofile, policy->host_key) >= 0
            || openrac_social_blocked(policy->host_key))) {
        return 0;
    }

    return (!mp_filter_choice(0, MP_FILTER_TRUST) || (policy->flags & MP_TRUSTED))
           && (!mp_filter_choice(0, MP_FILTER_LOCKED) || !(policy->flags & MP_LOCKED))
           && (!mp_filter_choice(0, MP_FILTER_FULL) || !(policy->flags & MP_FULL))
           && (!mp_filter_choice(0, MP_FILTER_AVAILABLE) || !*denial(policy, capacity))
           && (!(openrac_online.filters.voice || mp_filter_choice(0, MP_FILTER_VOICE))
               || (policy->flags & MP_VOICE))
           && (!openrac_online.filters.available
               || (!(policy->flags & MP_LOCKED) && !*denial(policy, capacity)));
}

/* Quick Match always applies the card and availability filters, even with Show All on. */
int mp_filters_open(const mp_listing* p, int capacity) {
    return mp_filters_show(p, capacity) && !(p->flags & (MP_FULL | MP_LOCKED | MP_HIDDEN))
           && (!p->phase || (p->flags & MP_OPEN_MATCH)) && (p->platforms & platform_bit())
           && (p->inputs & input_bit());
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
static int current_server(char* text, size_t size) {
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

    char address[MP_ADDRESS_BYTES];

    mp_net_address(address, host, port);
    const int n = snprintf(text, size, "%s", address);

    return n > 0 && (size_t)n < size && host[0] && port > 0;
}

/* Encode the endpoint for the original invitation commands. */
static int server_endpoint(char* hex, size_t size) {
    char text[200];

    if (!current_server(text, sizeof text) || strlen(text) * 2 + 1 > size) {
        return 0;
    }

    for (size_t i = 0; text[i]; i++) {
        snprintf(hex + 2 * i, 3, "%02x", (unsigned char)text[i]);
    }

    return 1;
}

/* Keep display names in the launcher until a signed result confirms who played. */
static void remember_names(void) {
    char request[1201] = "met2", answer[16];
    size_t used = 4;
    int rows = 0;

    for (int i = 0; i < openrac_online.count; i++) {
        const struct openrac_chat_member* member = &openrac_online.members[i];
        const char* key = openrac_social_key(member->session);
        const size_t n = strlen(member->name);

        if (!key[0] || !n || n > 32) {
            continue;
        }

        if (rows == 16 || used + 65 + 2 * n >= sizeof request) {
            (void)openrac_player_social(request, answer, sizeof answer);
            used = 4;
            rows = 0;
        }

        request[used++] = ' ';
        memcpy(request + used, key, 64);
        used += 64;

        for (size_t j = 0; j < n; j++) {
            unsigned char c = (unsigned char)member->name[j];

            snprintf(request + used, 3, "%02x", c >= 32 && c <= 126 ? c : '?');
            used += 2;
        }

        rows++;
    }

    if (rows) {
        (void)openrac_player_social(request, answer, sizeof answer);
    }
}

/* A visible player can share a lobby. Room codes stay private to invitations. */
void mp_filters_activity(int platform, int input, const char* label) {
    const openrac_social_profile* profile = openrac_social_read();

    if (profile && !profile->locked) {
        remember_names();
    }

    if (!profile || profile->invisible) {
        return;
    }

    char address[257];

    if (!current_server(address, sizeof address)) {
        address[0] = 0;
    }

    const char* stage = room.in ? "In staging" : "In lobby";

    if (openrac_online.match) {
        stage = "In match";
    }

    (void)openrac_social_activity(stage, address, !room.in && address[0], platform, input, label);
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

    if (!strncmp(command, "invited ", 8)) {
        for (size_t i = 0; address[i] && 2 * i + 2 < sizeof hex; i++) {
            snprintf(hex + 2 * i, 3, "%02x", (unsigned char)address[i]);
        }

        char asked[33] = "";

        sscanf(command + 8, "%32s", asked);
        snprintf(answer, size, "%d", !strcmp(hex, endpoint) && code[0] && same_code(asked, code));
    } else if (address[0]) {
        snprintf(answer, size, "1 %s %s", address, code);
    } else {
        answer[0] = 0;
    }

    return 1;
}

static int ask_launcher(const char* command, const char* endpoint, char* answer, size_t size) {
    return test_invitation(command, endpoint, answer, size)
           || openrac_player_social(command, answer, size);
}

/* A room code that an invitation the player opened in the launcher names, for this very game
 * server (its endpoint is checked here): JOIN2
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

/* Reads "SERIAL ADDRESS [CODE]". Returns 0 for anything else. */
static int read_opened(const char* answer, mp_opened* out) {
    char address[262] = "", code[34] = "";
    unsigned serial = 0;

    if (sscanf(answer, "%u %261s %33s", &serial, address, code) < 2 || serial == 0
        || strlen(address) >= sizeof out->address || (code[0] && !room_code(code))) {
        return 0;
    }

    out->serial = serial;
    snprintf(out->address, sizeof out->address, "%s", address);
    snprintf(out->code, sizeof out->code, "%s", code);

    return 1;
}

const mp_opened* mp_filters_invitation(void) {
    static mp_opened opened;
    static int64_t asked_ms;
    const int64_t now = mp_net_host_ms();

    if (!asked_ms || now - asked_ms >= 5000) {
        char answer[320];

        asked_ms = now ? now : 1;
        memset(&opened, 0, sizeof opened);

        if (ask_launcher("invitation", "", answer, sizeof answer)
            && !read_opened(answer, &opened)) {
            memset(&opened, 0, sizeof opened);
        }
    }

    return &opened;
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
    const int quick = create && mp_match_creating();
    static int32_t trusted_session;
    const char* trusted_test = openrac_env_string("OPENRAC_RAC3_MP_HOST_TRUSTED");

    if (create && !quick && trusted_session != srv.session && trusted_test && trusted_test[0]
        && strcmp(trusted_test, "0")) {
        /* A test run's host: the trusted-only switch starts on once per sign-in. */
        trusted_session = srv.session;
        openrac_online.filters.trusted = 1;
    }

    if (create && srv.account > 0) {
        mp_filters_refresh_blocks();
    }
    /* Quick Match makes an open game: of the player's own rules only the blocks and "players like
     * me" hold there. */
    const int voice =
        quick ? openrac_game_option("game_voice", 0) != 0 : mp_filter_choice(1, MP_FILTER_VOICE);
    const int idle = quick ? 0 : mp_filter_choice(1, MP_FILTER_FULL);
    const int ping = quick ? 0 : mp_filter_ping(1);

    const int hidden =
        !quick && (openrac_online.filters.hidden || mp_filter_choice(1, MP_FILTER_LOCKED));
    const int trusted =
        !quick && (openrac_online.filters.trusted || mp_filter_choice(1, MP_FILTER_TRUST));
    const int friends = quick ? 0 : nallowed;

    const int platforms = openrac_online.filters.same_platform ? platform_bit()
                          : quick                              ? 31
                                                               : mp_filter_platforms(1);
    const int inputs = openrac_online.filters.same_input ? input_bit()
                       : quick                           ? 63
                               : mp_filter_inputs(mp_filter_choice(1, MP_FILTER_INPUT));
    char deny[MP_POLICY_KEYS][65];
    int count = 0;

    if (create && mp_filter_choice(1, MP_FILTER_BLOCKS)) {
        for (int i = 0; i < nprofile; ++i) {
            if (key_index(deny, count, profile[i]) < 0) {
                memcpy(deny[count++], profile[i], 65);
            }
        }

        const openrac_social_profile* social = openrac_social_read();

        for (int i = 0; social && i < social->block_count && count < MP_POLICY_KEYS; ++i) {
            if (key_index(deny, count, social->blocks[i].key) < 0) {
                memcpy(deny[count++], social->blocks[i].key, 65);
            }
        }

        for (int i = 0; i < nblocks && count < MP_POLICY_KEYS; ++i) {
            if (key_index(deny, count, blocks[i]) < 0) {
                memcpy(deny[count++], blocks[i], 65);
            }
        }
    }

    uint8_t* field = create ? lobby.create_req + 0x78 : lobby.join_req + 0x30;
    char secret[33];

    mp_password_read(secret, field);
    memset(field, 0, MP_PASSWORD_BYTES);

    if ((create && !srv.admin && (ping || idle || voice == 2))
        || (!mp_filters_secure()
            && (secret[0]
                || (create
                    && (count || friends || inputs != 63 || platforms != 31 || hidden || trusted
                        || ping || idle))))) {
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

    lobby.create_trusted = create && trusted;
    mp_net_srv_begin(PACKET_PARTY, create ? PARTY_CREATE2 : PARTY_JOIN2);
    mp_net_srv_u8(MP_POLICY_VERSION);
    mp_net_srv_text(NET_FAMILY);
    mp_net_srv_u8(locals);

    if (create) {
        mp_net_srv_u8(lobby.own.max_players);
        mp_net_srv_text(label);
        mp_net_srv_u8(
            (voice ? MP_VOICE : 0) | (hidden ? MP_HIDDEN : 0) | (trusted ? MP_TRUSTED : 0)
        );
        mp_net_srv_u8(platforms);
        mp_net_srv_u8(inputs);
        send_keys(deny, count);
        send_keys(allowed, friends);

        if (srv.admin) {
            mp_net_srv_u8(ping >> 8);
            mp_net_srv_u8(ping & 255);
            mp_net_srv_u8(voice);
            mp_net_srv_u8(idle);
        }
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
            lobby.create_trusted,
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
    for (int i = 0; i < 64; ++i) {
        if (peers[i].session == id && id > 0) {
            return &peers[i];
        }
    }

    return NULL;
}

/* Never expose the private host block list through the roster. */
const char* mp_room_key(int32_t session) {
    const policy_member* peer = find_peer(session);

    return peer ? peer->key : "";
}

int mp_filters_blocked(int32_t session) {
    const policy_member* member = find_peer(session);

    return member && member->key[0]
           && (key_index(profile, nprofile, member->key) >= 0
               || openrac_social_blocked(member->key));
}

int mp_admin_role(int32_t session) {
    const policy_member* peer = find_peer(session);

    return peer && srv.admin && mp_filters_secure() ? peer->role : MP_PLAYER;
}

unsigned mp_admin_powers(int32_t session) {
    const policy_member* peer = find_peer(session);

    return peer && session != srv.session && mp_filters_secure() ? peer->actions : 0;
}

int mp_admin_game_mutes(void) {
    return creator_mutes && srv.admin && mp_filters_secure();
}

const char* mp_report_issuer(void) {
    return issuer;
}

unsigned mp_filters_actions(int32_t session) {
    const policy_member* p = find_peer(session);

    if (!p || session == srv.session || !mp_filters_secure()) {
        return 0;
    }

    /* A guest has no key: they can be blocked while they are here, but not let in for good. */
    return (p->actions & 511u) | (1u << ACTION_BLOCK) | (p->key[0] ? 1u << ACTION_ALLOW : 0);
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

    if (mp_admin_game_mutes()) {
        if (action == ACTION_MUTE_CHAT) {
            return "Mute chat for this game";
        }

        if (action == ACTION_MUTE_VOICE) {
            return "Mute voice for this game";
        }
    }

    const char* key = find_peer(session)->key;

    if (action == ACTION_BLOCK && !key[0]) {
        return mp_contacts_blocked(session, 0) ? "Unblock player" : "Block player";
    }

    if (action == ACTION_BLOCK && openrac_social_read()) {
        return openrac_social_blocked(key) ? "Unblock player" : "Block player";
    }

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

/* Only send receipts for lines actually displayed from the selected player. */
int mp_room_report(int32_t session, const char* reason) {
    char clean[129];

    if (!mp_filters_secure() || session <= 0 || session == srv.session || !reason
        || !mp_text_clean(clean, (const uint8_t*)reason, strlen(reason), 0)) {
        return 0;
    }

    const int64_t now = mp_net_host_ms();
    int count = 0;

    for (unsigned i = 0; i < 64 && count < 20; ++i) {
        if (reportable(&displayed[(next_line - 1 - i) % 64], session, now)) {
            ++count;
        }
    }

    if (!count && !(mp_filters_actions(session) & (1u << ACTION_REPORT))) {
        return 0;
    }

    mp_net_srv_begin(PACKET_PARTY, PARTY_ACTION);
    mp_net_srv_u8(ACTION_REPORT);
    mp_net_srv_i32(session);
    mp_net_srv_i32(3600);
    mp_net_srv_text(clean);
    mp_net_srv_u8(count);

    for (unsigned i = 0; i < 64 && count; ++i) {
        const chat_receipt* line = &displayed[(next_line - 1 - i) % 64];

        if (reportable(line, session, now)) {
            mp_net_srv_bytes(line->proof, sizeof line->proof);
            --count;
        }
    }

    mp_net_srv_end();

    return 1;
}

int mp_filters_action(int32_t session, int action) {
    if (!mp_filters_label(session, action)) {
        return 0;
    }

    if (action == ACTION_REPORT) {
        return mp_room_report(session, "Player report");
    }

    if (action == ACTION_BLOCK || action == ACTION_ALLOW) {
        const char* key = find_peer(session)->key;

        if (action == ACTION_BLOCK && !key[0]) {
            return mp_room_block(session, 0, !mp_contacts_blocked(session, 0));
        }

        if (action == ACTION_BLOCK && openrac_social_read()) {
            return openrac_social_blocked(key) ? openrac_social_unblock(key)
                                               : openrac_social_block(key);
        }

        return action == ACTION_BLOCK ? toggle_key(blocks, &nblocks, key)
                                      : toggle_key(allowed, &nallowed, key);
    }

    if (srv.admin) {
        if (action == ACTION_REPORT) {
            return mp_report_player(session, MP_OTHER, "", 0);
        }

        if (action == ACTION_KICK) {
            return mp_admin_kick(session, 0, "Player conduct");
        }

        if (action == ACTION_MUTE_CHAT || action == ACTION_MUTE_VOICE) {
            return action == ACTION_MUTE_CHAT ? mp_admin_chat(session, 60, "Player conduct")
                                              : mp_admin_voice(session, 60, "Player conduct");
        }

        if (action == ACTION_GRANT || action == ACTION_REVOKE) {
            return mp_admin_grant(session, action == ACTION_GRANT, "Server team");
        }

        return mp_admin_ban(session, action, 1440, "Player conduct");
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
    mp_net_srv_text("Player conduct");
    mp_net_srv_end();

    return 1;
}

/* A room's older line (ROOMS 2) comes with the receipt of the CHAT2 it first was. Write that frame
 * again: the packet, the sender, the lobby's channel, the format, the message number and the text. */
static void capture_replay(reader r) {
    char name[129];

    if (r.n < 6 || mp_net_rd_u8(&r) != 2) {
        return;
    }

    mp_net_rd_u8(&r); /* the room */
    uint8_t* raw = pending_line.raw;

    raw[0] = PACKET_CHAT2;
    memcpy(raw + 1, r.p, 4);
    r.p += 4;
    r.n -= 4;

    if (!mp_net_field(&r, name, sizeof name) || r.n < 14
        || r.n - 13 > sizeof pending_line.raw - 11) {
        return;
    }

    const uint8_t* after = r.p + 8; /* past the account */
    raw[5] = 0;
    raw[6] = after[4];
    memcpy(raw + 7, after, 4);
    memcpy(raw + 11, after + 5, r.n - 13);
    pending_line.length = (int)(r.n - 13) + 11;
}

/* Capture the canonical server bytes only until the display filter decides. */
void mp_filters_capture(int packet, reader body) {
    if (!srv.admin || !pending_line.sender) {
        return;
    }

    if (packet == PACKET_ROOMS) {
        capture_replay(body);
    } else if ((packet == PACKET_CHAT2 || packet == PACKET_WHISPER)
               && body.n < sizeof pending_line.raw) {
        pending_line.raw[0] = (uint8_t)packet;
        memcpy(pending_line.raw + 1, body.p, body.n);
        pending_line.length = (int)body.n + 1;
    }
}

/* Send the last 20 displayed lines in order. Receipts belong to this connection alone. */
void mp_filters_evidence(void) {
    const int64_t now = mp_net_host_ms();
    unsigned count = 0;
    const chat_receipt* lines[20];

    for (unsigned i = 0; i < 64 && count < 20; ++i) {
        const chat_receipt* line = &displayed[(next_line - i - 1) % 64];

        if (line->length && now - line->received < 120000) {
            lines[count++] = line;
        }
    }

    mp_net_srv_u8((int)count);

    while (count) {
        const chat_receipt* line = lines[--count];

        mp_net_srv_bytes(line->proof, 8);
        mp_net_srv_u8(line->length >> 8);
        mp_net_srv_u8(line->length & 255);
        mp_net_srv_bytes(line->raw, (size_t)line->length);
    }
}

int mp_filters_replayed(int32_t sender, int32_t message) {
    if (pending_line.sender == sender && pending_line.message == message) {
        for (unsigned i = 0; i < 64; ++i) {
            if (displayed[i].sender == sender && displayed[i].message == message
                && !memcmp(displayed[i].proof, pending_line.proof, sizeof pending_line.proof)) {
                pending_line.sender = 0;
                return 1;
            }
        }
    }

    return 0;
}

void mp_filters_delivered(int32_t sender, int32_t message) {
    if (sender > 0 && pending_line.sender == sender && pending_line.message == message) {
        displayed[next_line++ % 64] = pending_line;
    }

    pending_line.sender = 0;
}

void mp_filters_logout(void) {
    mp_filters_profile(NULL, 0);
    openrac_social_clear();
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
    mp_admin_reset();
    issuer[0] = 0;
    openrac_social_reset_peers();
    creator_mutes = 0;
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

    if (count > 32) {
        return 0;
    }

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
        const size_t used = mp_custom_listing(&policy, r.p, r.n, srv.admin);

        if (!used || players + policy.reserved > capacity) {
            return 0;
        }

        r.p += used;
        r.n -= used;
    }

    return r.n == 0;
}

static int read_roles(reader r) {
    const int before = mp_admin_self();
    policy_member next[64] = {0};
    char author[65] = "";

    if (!r.n) {
        return 0;
    }

    const int n = mp_net_rd_u8(&r);

    if (n > (srv.admin ? 64 : 32)) {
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

        if (next[i].session < 1 || next[i].actions > (srv.admin ? 4095u : 511u)) {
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

        if (srv.admin && (!r.n || (next[i].role = mp_net_rd_u8(&r)) > MP_MODERATOR)) {
            return 0;
        }
    }

    if (srv.admin) {
        reader check = r;

        if (!skip_string(&check, 64)) {
            return 0;
        }

        mp_net_rd_text(&r, author, sizeof author);

        if (strspn(author, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(author) || r.n != 1
            || r.p[0] > 1) {
            return 0;
        }

        creator_mutes = mp_net_rd_u8(&r);
    }

    if (r.n) {
        return 0;
    }

    memcpy(issuer, author, sizeof issuer);
    memcpy(peers, next, sizeof peers);

    /* An admin made a moderator must not keep the pages only an admin reads. */
    if (!mp_admin_reviews(mp_admin_self())
        || (mp_admin_manages(before) && !mp_admin_manages(mp_admin_self()))) {
        mp_admin_reset();
    }

    openrac_social_reset_peers();

    for (int i = 0; i < n; ++i) {
        openrac_social_bind(next[i].session, next[i].key);
    }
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

    if (op == PARTY_RESERVED && r.n == 8 && lobby.join_waiting && lobby.join_code[0]) {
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
        pending_line.length = 0;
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
