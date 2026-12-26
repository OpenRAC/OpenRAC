/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The connections to the OpenRAC servers: the hub (the login, the city list, the stats) and the
 * game server (the lobby's games and the rooms). Each is a TCP link of length-prefixed frames
 * (the Server README's "Wire format", MP_PROTOCOL.md layer 1).
 *
 * Owns both links (`srv` and `hub`), the frame being written (mp_net_srv_begin to mp_net_srv_end),
 * the readers of the frames that come back, the login's state (`net_login`) and the room's clock
 * (`server_clock`). Takes no part in what a packet means: mp_packets.c dispatches them. The game
 * never sees these links: the Medius and DME stand-ins (mp_lobby.c, mp_dme.c) write to them. */

#include "mp_bot.h"
#include "mp_custom_map.h"
#include "mp_fairplay.h"
#include "mp_net_internal.h"
#include "mp_replay.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

#ifndef _WIN32
#include <pthread.h>
#endif

/* Returns nonzero when OPENRAC_RAC3_NET_LOG asks for every lobby message and room packet to be
 * logged. */
int mp_net_log(void) {
    static int on = -1;

    /* The variable is read on the first call only; -1 means it has not been read yet. */
    if (on < 0) {
        const char* v = openrac_env_string("OPENRAC_RAC3_NET_LOG");

        on = v != NULL && *v != 0 && *v != '0';
    }

    return on;
}

/* The hub takes 10 frames at once from a player, then 2 a second, and drops what is over
 * (Server HUB_REQUEST_BURST, HUB_REQUEST_PER_SECOND): the hub link keeps under that, holding a
 * frame over budget until it may go. The game's login sends a dozen at once (stats, the city
 * list), and a dropped one is retried by the game only after its own timeout. */
#define HUB_REQUEST_BURST 8
#define HUB_REQUEST_MS 550 /* one more frame may go every this many ms */

/* The longest a connect may take for one of a name's addresses: the game's thread waits for it, so
 * an address that never answers (a firewall dropping the connect) stalls the menus this long at
 * most, not the system's minutes (the rac1/rac2 multiplayer mod's kConnectMs). */
#define CONNECT_WAIT_MS 3000

net_link srv, hub = {.paced = 1};

net_link* tx = &srv;

/* The host's clock in milliseconds, for PACKET_TIME, the room's clock and the waits: a steady
 * one, which the system's time being set (NTP, the user) never moves, as the rac1/rac2 multiplayer
 * mod's steady_clock (the wall clock moved the room's clock and every wait with it). */
int64_t mp_net_host_ms(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

/* The host's clock in nanoseconds, for the lobby's clocks (mp_func_L39_0067CEA0, mp_func_0012DCB0):
 * from the same monotonic source even across a wall-clock correction. */
int64_t mp_net_host_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER ticks, hz;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart / hz.QuadPart * 1000000000
           + ticks.QuadPart % hz.QuadPart * 1000000000 / hz.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
#endif
}

struct net_server_clock_state server_clock;

/* Starts a frame on the link `tx` names: room for its length, its `id`, then `opcode` unless it is
 * negative. */
void mp_net_srv_begin(int id, int opcode) {
    /* Always reserve a complete legal frame. A connection which exhausts the hard
     * limit fails explicitly instead of losing individual reliable records. */
    if (tx->out_len > LINK_OUT - LINK_FRAME_MAX) {
        rac3_mp_log(
            "[warning] rac3: queue exhausted session=%d bytes=%zu\n", tx->session, tx->out_len
        );
        mp_net_link_close(tx);
    }

    tx->frame = tx->out_len;
    tx->out_len += 4;
    tx->out[tx->out_len++] = (uint8_t)id;

    /* Some packets have no opcode byte, and a negative `opcode` leaves it out. */
    if (opcode >= 0) {
        tx->out[tx->out_len++] = (uint8_t)opcode;
    }
}

/* Queue a frame for the hub. The next frame belongs to the game server again. */
void mp_net_hub_begin(int id, int opcode) {
    tx = &hub;
    mp_net_srv_begin(id, opcode);
}

/* Appends one byte to the frame being written. */
void mp_net_srv_u8(int v) {
    tx->out[tx->out_len++] = (uint8_t)v;
}

/* Appends `v` to the frame being written, big-endian as the server reads it. */
void mp_net_srv_i32(int32_t v) {
    tx->out[tx->out_len++] = (uint8_t)(v >> 24);
    tx->out[tx->out_len++] = (uint8_t)(v >> 16);
    tx->out[tx->out_len++] = (uint8_t)(v >> 8);
    tx->out[tx->out_len++] = (uint8_t)v;
}

/* Appends `n` bytes from `p` to the frame being written. */
void mp_net_srv_bytes(const void* p, size_t n) {
    memcpy(tx->out + tx->out_len, p, n);
    tx->out_len += n;
}

/* A string: its length as a big-endian short (-1 for an empty one), then its bytes. */
void mp_net_srv_text(const char* s) {
    const size_t n = strlen(s);
    const uint16_t len = n == 0 ? 0xFFFFu : (uint16_t)n;

    tx->out[tx->out_len++] = (uint8_t)(len >> 8);
    tx->out[tx->out_len++] = (uint8_t)len;
    mp_net_srv_bytes(s, n);
}

/* The game thread can spend seconds inside a map load without a single poll.
 * The only other writer sends an immutable TIME(0), never touching guest memory,
 * callbacks, or the game thread's buffers. Serialize partial writes in both directions. */
static struct {
    int running, active, stop, busy, failed;
    int64_t last;
    size_t pending;
#ifdef _WIN32
    HANDLE thread;
#else
    pthread_t thread;
#endif
} pulse;

#ifdef _WIN32
static SRWLOCK pulse_lock = SRWLOCK_INIT;
#define PULSE_LOCK() AcquireSRWLockExclusive(&pulse_lock)
#define PULSE_UNLOCK() ReleaseSRWLockExclusive(&pulse_lock)
#else
static pthread_mutex_t pulse_lock = PTHREAD_MUTEX_INITIALIZER;
#define PULSE_LOCK() pthread_mutex_lock(&pulse_lock)
#define PULSE_UNLOCK() pthread_mutex_unlock(&pulse_lock)
#endif

/* Finish a short TIME write before any foreground frame is allowed on the stream. */
static int pulse_flush(void) {
    static const uint8_t time_zero[13] = {0, 0, 0, 9, PACKET_TIME};

    if (pulse.failed) {
        return 0;
    }

    while (pulse.pending) {
        const int n = openrac_transport_write(
            srv.stream, time_zero + sizeof time_zero - pulse.pending, pulse.pending
        );

        if (n <= 0) {
            return n;
        }

        pulse.pending -= (size_t)n;
    }

    return 1;
}

#ifdef _WIN32
static DWORD WINAPI pulse_main(LPVOID unused) {
#else
static void* pulse_main(void* unused) {
#endif
    (void)unused;

    for (;;) {
#ifdef _WIN32
        Sleep(100);
#else
        const struct timespec wait = {0, 100000000};
        nanosleep(&wait, NULL);
#endif
        PULSE_LOCK();

        if (pulse.stop) {
            PULSE_UNLOCK();
            return 0;
        }

        const int64_t now = mp_net_host_ms();

        if (pulse.active && !pulse.busy && !pulse.pending && now - pulse.last >= KEEP_ALIVE_MS) {
            pulse.pending = 13;
            pulse.last = now;
        }

        if (!pulse_flush()) {
            pulse.failed = 1;
            pulse.active = 0;
        }

        PULSE_UNLOCK();
    }
}

/* Keep the same writer until the socket closes. Finishing a short write
 * matters even when the room ends before the next lobby request. */
void mp_net_heartbeat_pause(void) {
    PULSE_LOCK();
    pulse.active = 0;
    PULSE_UNLOCK();
}

/* Start after the server assigns a room. A reconnect always gets a fresh worker. */
void mp_net_heartbeat_start(void) {
    if (srv.stream == NULL) {
        return;
    }

    if (pulse.running) {
        PULSE_LOCK();
        pulse.active = 1;
        pulse.last = mp_net_host_ms();
        PULSE_UNLOCK();
        return;
    }

    pulse.active = 1;
    pulse.last = mp_net_host_ms();
    pulse.busy = srv.out_len != 0;
    pulse.pending = 0;
    pulse.failed = 0;
    pulse.stop = 0;
#ifdef _WIN32
    pulse.thread = CreateThread(NULL, 0, pulse_main, NULL, 0, NULL);
    pulse.running = pulse.thread != NULL;
#else
    pulse.running = pthread_create(&pulse.thread, NULL, pulse_main, NULL) == 0;
#endif
    if (!pulse.running) {
        rac3_mp_log("[warning] rac3: failed to start loading keepalive\n");
    }
}

/* Join before closing the socket so descriptor reuse cannot reach another room. */
static void pulse_stop(void) {
    if (!pulse.running) {
        return;
    }

    PULSE_LOCK();
    pulse.stop = 1;
    PULSE_UNLOCK();
#ifdef _WIN32
    WaitForSingleObject(pulse.thread, INFINITE);
    CloseHandle(pulse.thread);
#else
    pthread_join(pulse.thread, NULL);
#endif
    pulse.running = 0;
}

/* Only one writer may have an unfinished frame. The worker waits for a flush
 * of the entire foreground queue, including the tail of a partial frame. */
static int stream_write(net_link* l, const uint8_t* bytes, size_t length) {
    if (l != &srv || !pulse.running) {
        return openrac_transport_write(l->stream, bytes, length);
    }

    PULSE_LOCK();
    int n = pulse_flush();

    if (n > 0) {
        n = openrac_transport_write(l->stream, bytes, length);
    }

    pulse.busy = n <= 0 || (size_t)n < length;

    if (n > 0) {
        pulse.last = mp_net_host_ms();
    }

    PULSE_UNLOCK();

    return n;
}

/* Reads also update the TLS session. The worker never enters the transport
 * while the game thread is advancing a handshake or processing a record. */
int mp_net_link_read(net_link* l) {
    const int shared = l == &srv && pulse.running;

    if (shared) {
        PULSE_LOCK();

        if (pulse.failed) {
            PULSE_UNLOCK();
            return 0;
        }
    }

    const int n = openrac_transport_read(l->stream, l->in + l->in_len, LINK_IN - l->in_len);

    if (!l->negotiated && openrac_transport_protocol(l->stream)) {
        l->negotiated = 1;
        rac3_mp_log(
            "[info] rac3: online: %s negotiated %s\n",
            l == &hub ? "hub" : "server",
            openrac_transport_protocol(l->stream)
        );
    }

    if (shared) {
        PULSE_UNLOCK();
    }

    return n;
}

/* Closes the link's socket and marks it failed, dropping the output it had not sent. */
void mp_net_link_close(net_link* l) {
    int held = 0;

    if (l == &srv) {
        pulse_stop();
        held = mp_resume_drop();

        if (!held) {
            mp_chat_close();
        }

        l->chat = l->notices = 0;
        l->state_relay = l->state_repeat = 0;
    }

    /* A link that never connected has no socket to close. */
    if (l->stream != NULL) {
        l->failure = openrac_transport_error(l->stream);

        if (l->failure) {
            rac3_mp_log("[warning] rac3: online: %s\n", l->failure);

            if (l == &hub) {
                rac3_mp_ui_game_notice_detail(TEXT_CONNECTION_FAILED, l->failure);
            }
        }

        openrac_transport_close(l->stream);
    }

    l->stream = NULL;
    l->state = -1;
    l->login = LOGIN_OFFER;
    l->out_len = 0;
    l->head = 0;
    l->partial = 0;
    l->filters = l->locked = l->unlocking = 0;
    l->rooms = l->invites = l->notices = 0;
    l->admin = l->protocol_min = l->protocol_max = 0;
    l->features = 0;
    l->verified_index = 0;
    l->account = 0;

    /* The clock offset belongs to the game server the link was to. */
    if (l == &srv && !held) {
        memset(&server_clock, 0, sizeof server_clock);
    }
}

int srv_up;

/* Closes the game server's link on purpose (another city, another account, logged out). */
void mp_net_srv_close(void) {
    mp_resume_clear();

    if (net_login.direct || net_login.hubless) {
        mp_net_stats_forget();
    }

    mp_net_party_leave();
    mp_net_link_flush(&srv);
    mp_net_link_close(&srv);
    srv.session = 0;
    rac3_mp_ui_reset();
    srv_up = 0;
}

/* Finish the length. sceGsSyncV sends the completed frames together. */
void mp_net_srv_end(void) {
    net_link* l = tx;

    tx = &srv;
    const uint32_t len = (uint32_t)(l->out_len - l->frame - 4);
    uint8_t* p = l->out + l->frame;

    const int held = l == &srv && !mp_resume_allows(p[4], len > 1 ? p[5] : -1);

    if (l == &srv && p[4] == PACKET_RELAY) {
        mp_replay_sent(p + 4, len, held || l->stream == NULL);
    }

    if (held) {
        l->out_len = l->frame;
        return;
    }

    p[0] = (uint8_t)(len >> 24);
    p[1] = (uint8_t)(len >> 16);
    p[2] = (uint8_t)(len >> 8);
    p[3] = (uint8_t)len;

    /* A frame for a link that is down is dropped, so the buffer does not fill. */
    if (l->stream == NULL) {
        l->out_len = 0;
        return;
    }

    if (l->out_len >= LINK_OUT / 2) {
        mp_net_link_flush(l);
    }
}

/* Sends what L has queued: all of it, or on a paced link the whole frames its budget allows. What
 * the socket does not take now (its buffer full: a slow link) stays queued for the next call, so
 * the game's thread never waits on a server that has stopped reading; its frames already counted
 * against the budget are `head`. */
void mp_net_link_flush(net_link* l) {
    /* There is nothing to send on a link that is down or has nothing queued. */
    if (l->stream == NULL || l->out_len == 0) {
        return;
    }

    size_t end = l->out_len;

    /* Only the hub's link keeps to the hub's request budget. */
    if (l->paced) {
        const int64_t now = mp_net_host_ms();

        /* A new connection starts with a full budget. */
        if (l->tokens_ms == 0) {
            l->tokens = HUB_REQUEST_BURST;
            l->tokens_ms = now;
        }

        /* One token comes back every HUB_REQUEST_MS since the last, up to the burst. */
        while (l->tokens < HUB_REQUEST_BURST && now - l->tokens_ms >= HUB_REQUEST_MS) {
            l->tokens++;
            l->tokens_ms += HUB_REQUEST_MS;
        }

        /* A full budget restarts its clock, so the idle time is not saved up. */
        if (l->tokens == HUB_REQUEST_BURST) {
            l->tokens_ms = now;
        }

        end = l->head;

        /* Whole frames go out while tokens are left; their 4-byte big-endian length gives each
         * one's end. */
        while (l->tokens > 0 && l->out_len - end >= 4) {
            const uint8_t* p = l->out + end;

            end += 4 + ((size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3]);
            l->tokens--;
        }

        /* No token is left: the frames wait for the next call. */
        if (end == 0) {
            return;
        }
    }

    size_t sent = 0;

    /* The socket is nonblocking, so a send may take part of the data; it is repeated until all is
     * gone. */
    while (sent < end) {
        const int n = stream_write(l, l->out + sent, end - sent);

        /* A send that fails or returns nothing means the connection is gone, unless the socket is
         * only full. */
        if (n <= 0) {
            /* A full socket buffer: the rest goes at the next flush. */
            if (n < 0) {
                /* The TLS record may include part of the next movement frame.
                 * Never coalesce an offered prefix until the retry completes. */
                l->partial = end;
                break;
            }

            rac3_mp_log("[warning] rac3: online: the %s went away\n", l == &hub ? "hub" : "server");
            mp_net_link_close(l);
            break;
        }

        sent += (size_t)n;
    }

    /* The link closed while sending, and mp_net_link_close already cleared its buffer. */
    if (l->stream == NULL) {
        return;
    }

    if (!l->paced && sent) {
        size_t boundary = sent == l->out_len ? sent : l->partial;

        while (boundary < sent) {
            reader r = {l->out + boundary, l->out_len - boundary};

            boundary += 4 + (uint32_t)mp_net_rd_i32(&r);
        }

        l->partial = boundary - sent;
    }

    memmove(l->out, l->out + sent, l->out_len - sent);
    l->out_len -= sent;
    l->head = end - sent;
}

/* A full output queue is a terminal transport failure. The following pump reports it
 * to the guest, just as it would a failed write. */
int mp_net_srv_room(size_t n) {
    if (n > LINK_FRAME_MAX - 16 || srv.out_len > LINK_OUT - LINK_FRAME_MAX) {
        rac3_mp_log(
            "[warning] rac3: send overflow session=%d bytes=%zu\n", srv.session, srv.out_len
        );
        mp_net_link_close(&srv);
        return 0;
    }

    return srv.stream != NULL;
}

/* OPENRAC_SERVER's address: host:port, [v6]:port or [v6], a bare name or IPv4, or a bare IPv6
 * address (more than one colon and no brackets: no port). HOST and PORT keep their defaults for
 * what it leaves out. */
int mp_net_split_address(
    const char* text, char* host, size_t host_size, char* port, size_t port_size
) {
    const char* colon = strchr(text, ':');
    const char* end = text + strlen(text);
    const char* service = NULL;

    if (*text == '[') {
        end = strchr(++text, ']');

        if (!end || (end[1] && end[1] != ':')) {
            return 0;
        }

        if (end[1]) {
            service = end + 2;
        }
    } else if (colon && !strchr(colon + 1, ':')) {
        end = colon;
        service = colon + 1;
    }
    /* Reject excess input before copying. A truncated prefix can name a different peer. */
    const size_t length = (size_t)(end - text);

    if (!length || length >= host_size || (length > 253 && text[253] != '.')) {
        return 0;
    }

    if (service) {
        const size_t n = strlen(service);

        if (!n || n > 5 || n >= port_size || strspn(service, "0123456789") != n || atoi(service) < 1
            || atoi(service) > 65535) {
            return 0;
        }

        memcpy(port, service, n + 1);
    }

    memcpy(host, text, length);
    host[length] = 0;

    return 1;
}

/* Both Medius login routes pass here before opening a socket. The modal takes a copy and
 * waits for the retail login popup to close. Never put local file paths in HELLO. */
static int mods_loaded(const char* link) {
    /* The game's "Login failed" over the mods to turn off (it has no words for mods). */
    char message[512];
    unsigned index = 0;

    snprintf(
        message, sizeof message, "%s", openrac_say("Please turn off these mods and try again: ")
    );

    for (;;) {
        const struct openrac_online_mod mod = openrac_game_online_mod(index);

        if (!mod.id) {
            break;
        }

        const size_t used = strlen(message);
        const char* name = mod.name && *mod.name ? mod.name : mod.id;

        if (mp_net_log()) {
            rac3_mp_log("[warning] rac3: login mod link=%s id=%s\n", link, mod.id);
        }

        snprintf(message + used, sizeof message - used, "%s%s", index ? ", " : "", name);
        ++index;
    }

    if (index) {
        rac3_mp_ui_game_notice_detail(TEXT_LOGIN_FAILED, message);
    }

    return index != 0;
}

/* Connects L to HOST:PORT and says hello under NAME. The game thread waits for the TCP connection
 * (a local or LAN server answers at once), never for an answer. */
int mp_net_link_open(net_link* l, const char* host, const char* port, const char* name) {
    const char* what = l == &hub ? "hub" : "game server";
    const char* plain = openrac_env_string("OPENRAC_PLAIN_SERVER");

    l->failure = NULL;
    l->refusal[0] = 0;
    l->refusal_text = 0;
    l->negotiated = 0;
    l->login = LOGIN_OFFER;

    if (mods_loaded(what)) {
        l->state = -1;
        return 0;
    }

    if (l == &srv && (mp_resume_active() || net_login.hubless)) {
        plain = NULL;
    }

    snprintf(l->host, sizeof l->host, "%s", host);
    l->port = atoi(port);
    l->stream = openrac_transport_connect(host, port, CONNECT_WAIT_MS, plain, &l->ticket);

    if (!l->stream) {
        rac3_mp_log("[warning] rac3: online: cannot connect to the %s\n", what);
        l->state = -1;
        return 0;
    }

    if (l == &srv) {
        mp_resume_endpoint(host, port);
        mp_custom_link_opened();
    }

    l->alive_ms = 0;
    l->head = 0;
    l->partial = 0;
    l->ui_answered = 0;
    l->login_ms = l->heard_ms = l->pumped_ms = mp_net_host_ms();
    l->in_len = 0;
    l->out_len = 0;
    l->filters = l->locked = l->unlocking = 0;
    l->rooms = l->invites = l->notices = 0;
    l->admin = l->protocol_min = l->protocol_max = 0;
    l->features = 0;
    l->tokens_ms = 0; /* a new connection: a full budget */
    l->state = 2;
    rac3_mp_log("[info] rac3: online: connected to the OpenRAC %s as %s\n", what, name);
    /* The initial address may itself be a locked standalone region. Request
     * the channel handshake there too, before checking FEATURE_SERVERS. */
    /* Discovery stays at 48. The game link adds structured notices (CLIENT_CHAT is always set). */
    const int extensions =
        EXT_RESULTS | EXT_FILTERS
        | (l == &srv ? EXT_SECURE_UDP | EXT_VOICE | EXT_RELAY_STATE | EXT_PING | EXT_FAIRPLAY
                           | EXT_NOTICES | EXT_ROOMS | EXT_INVITES | EXT_ADMIN | EXT_SCORE_PING
                           | EXT_MODERATOR | EXT_VOICE_MUTE | EXT_QUICK_MATCH | EXT_STATE_REPEAT
                           | EXT_MAPS | EXT_LATE_JOIN | EXT_BOTS
                     : 0);
    const int flags = (l == &srv ? CLIENT_RESUMES : 0) | CLIENT_SLOTS | CLIENT_KEEPS_ALIVE
                      | CLIENT_KEYS | CLIENT_INTEGRITY | CLIENT_POLICY | CLIENT_CHAT
                      | CLIENT_EXTENDED;

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: hello link=%s city=%d flags=%d extensions=%d\n",
            l == &hub ? "hub" : "server",
            net_login.picked,
            flags,
            extensions
        );
    }

    /* Another server may have no bots; a link that comes back is to the same one. */
    if (l == &srv && !mp_resume_active()) {
        mp_bots_forget();
    }

    tx = l;
    mp_net_srv_begin(PACKET_HELLO, -1);
    mp_net_srv_text(NET_VERSION);
    /* The hub may have added a public tag. The city assigns it again after proof. */
    const size_t length = strlen(name);
    char base[17];

    if (!mp_label_valid((const uint8_t*)name, length)) {
        name = "Player";
    } else if (length > 16) {
        memcpy(base, name, length - 6);
        base[length - 6] = 0;
        name = base;
    }
    /* Service labels belong to the authenticated reply, never the proposed HELLO name. */
    mp_net_srv_text(mp_text_name_allowed(name, NULL) ? name : "Player");
    mp_net_srv_u8(flags);
    mp_net_srv_u8(RELAY_PROTOCOL >> 8);
    mp_net_srv_u8(RELAY_PROTOCOL);
    mp_net_srv_text(openrac_build_commit());
#ifdef RAC3_PAL
    mp_net_srv_u8(1);
#else
    mp_net_srv_u8(2);
#endif
    mp_net_srv_u8(mp_net_width());
    mp_net_srv_text("none"); /* Any nonempty inventory already stopped this login. */
    mp_net_srv_i32(extensions);
    mp_net_srv_end();

    return 1;
}

/* ---- The login: the hub's account, then the game server picked from its list ---- */

struct net_login_state net_login = {.region = -1, .picked = -1};

/* Connects to the hub (OPENRAC_SERVER) and says hello under NAME; the login goes once its UDP offer
 * says it is a hub. */
int mp_net_hub_open(const char* name) {
    /* The hub is connected once; a second call keeps the open link. */
    if (hub.stream != NULL) {
        return 1;
    }

    mp_servers_close();
    net_login.hubless = net_login.hubless_session = net_login.direct = 0;
    snprintf(net_login.host, sizeof net_login.host, "%s", HUB_DEFAULT_HOST);
    snprintf(net_login.port, sizeof net_login.port, "%s", HUB_DEFAULT_PORT);
    const char* env = openrac_env_string("OPENRAC_SERVER");

    /* OPENRAC_SERVER overrides the default hub address. */
    if (env != NULL && *env != 0) {
        if (!mp_net_split_address(
                env, net_login.host, sizeof net_login.host, net_login.port, sizeof net_login.port
            )) {
            return 0;
        }
    }

    if (mp_net_link_open(&hub, net_login.host, net_login.port, name)) {
        return 1;
    }

    /* A login stopped for its mods would be stopped at any other server too. */
    return openrac_game_online_mod(0).id == NULL && mp_net_hubless_open();
}

int mp_net_hubless_open(void) {
    lobby.regions_count = 0;
    mp_net_own_cities(1);

    if (lobby.regions_count == 0) {
        return 0;
    }

    rac3_mp_log("[warning] rac3: online: no hub, playing on the servers known here\n");
    net_login.hubless = 1;
    net_login.picked = lobby.regions_count - 1; /* the newest */
    net_login.tried_ms = 0;
    mp_net_srv_ensure();

    return srv.stream != NULL;
}

/* A game server named directly in OPENRAC_SERVER (no hub): connected and greeted under NAME. */
int mp_net_srv_open(const char* name) {
    /* The game server is connected once; a second call keeps the open link. */
    if (srv.stream != NULL) {
        return 1;
    }

    return mp_net_link_open(&srv, net_login.host, net_login.port, name);
}

/* ---- Reading the server's frames ---- */

/* Reads one byte, or 0 once the frame is used up. */
int mp_net_rd_u8(reader* r) {
    /* A short frame reads as zeros rather than past its end. */
    if (r->n < 1) {
        return 0;
    }

    r->n--;

    return *r->p++;
}

/* Reads a big-endian 32-bit field, or 0 once the frame is used up. */
int32_t mp_net_rd_i32(reader* r) {
    /* A short frame reads as zero and is marked used up, so later fields read as zero too. */
    if (r->n < 4) {
        r->n = 0;
        return 0;
    }

    const int32_t v = (int32_t)((uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16
                                | (uint32_t)r->p[2] << 8 | r->p[3]);
    r->p += 4;
    r->n -= 4;

    return v;
}

/* Reads a big-endian 16-bit field. */
int mp_net_rd_u16(reader* r) {
    const int hi = mp_net_rd_u8(r);

    return hi << 8 | mp_net_rd_u8(r);
}

/* A string read into a bounded destination without truncating overlong or partial frames. */
int mp_net_field(reader* r, char* out, size_t capacity) {
    if (r->n < 2) {
        return 0;
    }

    const int size = mp_net_rd_u16(r);
    const size_t n = size == 65535 ? 0 : (size_t)size;

    if (n >= capacity || n > r->n || memchr(r->p, 0, n)) {
        return 0;
    }

    memcpy(out, r->p, n);
    out[n] = 0;
    r->n -= n;
    r->p += n;

    return 1;
}

/* Reads a server string (a big-endian length, -1 for an empty one, then its bytes) into `out`, cut
 * to `size` bytes with a zero. */
void mp_net_rd_text(reader* r, char* out, size_t size) {
    const int16_t len = (int16_t)mp_net_rd_u16(r);
    size_t n = len < 1 ? 0 : (size_t)len;

    /* A length past the frame's end is cut to what the frame holds. */
    if (n > r->n) {
        n = r->n;
    }

    const size_t copied = n < size - 1 ? n : size - 1;

    memcpy(out, r->p, copied);
    out[copied] = 0;
    r->p += n;
    r->n -= n;
}

/* Appends `v` to the frame as a 64-bit big-endian field, its sign carried into the high word. */
void mp_net_srv_i64(int32_t v) {
    mp_net_srv_i32(v < 0 ? -1 : 0);
    mp_net_srv_i32(v);
}
