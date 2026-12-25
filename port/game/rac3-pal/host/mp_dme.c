/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * DME, the game's room library, at the session level: the room's connection, the session callbacks
 * (joined, a client came or went, the host), the messages in and out, the room's clock and the
 * kernel timers the network uses. The server validates and relays each send to the other
 * members. PACKET_RELAY and authenticated movement share DME's receive path (0x0014CE48),
 * which runs the game's handlers.
 *
 * Owns `dme`. The stand-ins below replace the game's DME functions (rac3-decomp src/mp_core/14*.c);
 * the net objects (DME's replicated state) are mp_netobj.c. */

#include "mp_net_internal.h"
#include "mp_text.h"
#include "mp_validate.h"
#include "openrac/game_host.h"

/* DmeConn's fields the game reads (protocol.md, "In-game"). */
#define CONN_SIZE 0x480

#define CONN_STATE 0x430
#define CONN_SLOT 0x434
#define CONN_CLIENTS 0x43C
#define CONN_TRANSPORT 0x448

/* The first byte of a PACKET_RELAY payload is the kind (RELAY_* in mp_protocol.h): a DME packet
 * follows (RELAY_ROOM_PACKET); a net object (RELAY_OBJECT): id, type, owner, creator, then its
 * data; or a net object released (RELAY_OBJECT_RELEASE): its id (the game never destroys one). */

struct net_dme_state dme;

/* Writes this console's index, the host's index and the room's width into the game's connection. */
void mp_net_dme_conn_refresh(void) {
    /* Before the game connects to the room there is no connection to write. */
    if (dme.conn == 0) {
        return;
    }

    const member* host = mp_net_room_member(room.host);

    GREF(int32_t, dme.conn + CONN_MY_INDEX) = mp_net_room_index_of(srv.session);
    GREF(int32_t, dme.conn + CONN_HOST_INDEX) = host != NULL ? host->index : 0x100;
    GREF(int32_t, dme.conn + CONN_CLIENTS) = room.capacity;
}

/* Calls a session callback of the game with an argument block: words at +0, +4 and +8. */
void mp_net_dme_callback(int32_t fn, int32_t w0, int32_t w4, int32_t w8) {
    /* The game may leave a callback unset, and an unset one is skipped. */
    if (fn == 0) {
        return;
    }

    GREF(int32_t, dme.args + 0) = w0;
    GREF(int32_t, dme.args + 4) = w4;
    GREF(int32_t, dme.args + 8) = w8;
    GFN(void (*)(int), (gaddr)fn)((int)dme.args);
}

/* func_0014BF20 takes the median of all 100 entries, even before the ring
 * fills. Seed the empty suffix with the first one-way relay estimate, and
 * clear the ring when that client number changes hands. */
void mp_net_latency_sample(int client, int milliseconds) {
    const gaddr t = (gaddr)GFN(int (*)(int), 0x0014F690u)(client);
    if (!t) {
        return;
    }
    if (milliseconds < 0) {
        memset(G(t), 0, 408);
        return;
    }
    uint32_t count = GREF(uint32_t, t + 400);
    const unsigned index = GREF(uint32_t, t + 404) % 100;
    if (!count) {
        for (int i = 0; i < 100; i++) {
            GREF(int32_t, t + 4 * i) = milliseconds;
        }
    }
    GREF(int32_t, t + 4 * index) = milliseconds;
    GREF(uint32_t, t + 400) = count < 100 ? count + 1 : 100;
    GREF(uint32_t, t + 404) = (index + 1) % 100;
}

/* Client `client` left. func_001970F8 raises slot zero to START on a host that loses its player.
 * On the PS2 the staging room closes with its host, so nothing follows. Here the room lives on
 * under the elected host, and the sentinel would start the match: put the slot back to empty. */
static void member_leave(int client) {
    const int locked = mp_net_match_locked();
    mp_net_dme_callback(dme.cb_client, 1, (int)dme.conn, client);
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));
    if (!locked && gs && GREF(int16_t, gs + 0xF0) == 7) {
        GREF(int16_t, gs + 0xF0) = 0;
    }
}

/* Tells the game which members are in the session now: who came (kind 0) and who went (1). */
void mp_net_dme_report_members(void) {
    /* The game hears of other members only once it has joined the session. */
    if (!dme.joined) {
        return;
    }

    const int me = mp_net_room_index_of(srv.session);

    /* Compare sessions as well as stable slots. Finish every departure before any replacement. */
    for (int i = 0; i < GAME_CLIENTS; i++) {
        const member* m = mp_net_room_member_at(i);
        const int32_t old = dme.reported[i];
        if (old && (!m || m->excluded || old != m->id || i == me)) {
            dme.reported[i] = 0;
            mp_net_latency_sample(i, -1);
            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: member leave gen=%u session=%d client=%d\n",
                    dme.generation,
                    old,
                    i
                );
            }
            member_leave(i);
            if (room.in) {
                mp_net_obj_depart(i, old);
            }
        }
    }
    for (int i = 0; i < GAME_CLIENTS; i++) {
        const member* m = mp_net_room_member_at(i);
        if (m && !m->excluded && !m->away && i != me && !dme.reported[i]) {
            dme.reported[i] = m->id;
            if (server_clock.known) {
                mp_net_latency_sample(i, (int)(server_clock.rtt / 2));
            }
            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: member join gen=%u session=%d client=%d\n",
                    dme.generation,
                    m->id,
                    i
                );
            }
            mp_net_dme_callback(dme.cb_client, 0, (int)dme.conn, i);
        }
    }
}

/* DmePoll is copied to the monitor by func_0014F298, even if the caller ignores the
 * update result. Slot 0 and peerStatus both carry a dispatcher failure (func_0014F0A8). */
static void dme_status(int error) {
#ifdef RAC3_PAL
    const gaddr poll = 0x001CD930u;
#else
    const gaddr poll = 0x001CDAB0u;
#endif
    dme.error = error;
    GREF(int32_t, poll + 8) = error;
    GREF(int32_t, poll + 36) = error;
}

static net_event* take_event(net_event* previous);

/* ---- Losing the room during a match ----
 *
 * Game: the game mode's update (func_L39_005FBF18, L39_005FBF18.c) turns a match whose connection
 * failed (Session.errors over 1250 with an error, not offline) into an offline match this console
 * plays on alone. It first raises the lost-connection flag D_L39_00242A04 and turns the options'
 * HELPDESK TEXT (D_001A5815) off: from then on every local view's HUD pass (func_L39_00635270)
 * draws the game's network-error box (func_L39_00634F80: text 0x1280, "A network error occurred,
 * please check your network connection.", in a dark panel at the bottom middle of the view), and
 * no help message (help_show_mp, func_L39_00648960) can open over it. Nothing clears the flag: it
 * is in the map's .lit, so the box stays until the map is left (the match's end loads level 39
 * afresh). Then it copies each local player's PlayerData (0x90 bytes) to D_002357A0 and the
 * GameSettings (0x1A4 bytes) to D_002359E0 and points D_00241640 at that copy, marks this client
 * kept (func_00197528), tears the session down (func_00196038), clears the mark (func_00197538),
 * sets Session.offline and Session.host, and points each local NetPlayer back at its copy with its
 * removal cancelled (+0x1A4, D_00241644). While the mark is set the game's own callbacks spare this
 * console: the client-leave hook (func_001970F8) keeps it in the client list, the removal pass
 * (func_00199900) keeps its NetPlayer, the settings destructor (func_001999E8) keeps the copy, and
 * the hero destructor (func_L39_00666E48) skips local heroes.
 *
 * Port: a lost game server, the server's END or a kick ends the room at once (mp_net_party_gone),
 * and mp_net_dme_end destroyed every net object, this console's PlayerData too. With no mark the
 * hero destructor released the local hero's moby and zeroed its +0x2524, and the next local
 * player update (func_L39_0065F4B8 -> func_L39_0062B838 -> func_L01_00440AD8 on a null moby) wrote
 * past the scratchpad (SIGSEGV at 0x70056420 in pf-h40). In every harness crash of that kind
 * (pf-h40, ps-a40, ps-b40, ps-c40, ps-i40, ps2-i40, ps2e-a40, d1-nb40) the room was lost to this
 * console's own close of the server link after an unresolved unit message (dme_deliver's 30 s
 * limit), on several consoles in the same frame; the periodic channel 5 MATCH_STATE frames before
 * it were not a match end. Killing the server mid-match reproduces it on builds without this
 * conversion (4 or 5 of 6 consoles a run) and not with it. The same conversion now runs around the
 * port's teardown when a match is running, so the player plays on alone, as on the original game,
 * until they quit. A planned leave (mp_net_party_leave) is not converted: the game is leaving the
 * map itself.
 *
 * In a room of more than 8 a local player can sit in slot 8 or up, whose entries live in the
 * port's tables (mp_wide.c), and the conversion covers them as the game's covers slots 0-7: the
 * settings' slots 8 and up are copied beside D_002359E0 before the teardown's leave callbacks
 * (rac3_mp_wide_keep_settings); the teardown keeps the remote players' table past 8, where such a
 * player's NetPlayer is, as func_00196038 skips func_001990D8 while the mark is set; and the room's
 * width stays, so the map goes on walking that hero, until a program other than level 39 loads
 * (rac3_mp_wide_play_offline). Before this, the end of the session cleared those entries and put
 * the width back to 8, so such a player lost its NetPlayer, PlayerData and hero walk.
 *
 * Clients: only this console; the others have lost it as a departed player. */
#ifdef RAC3_PAL
#define KEPT_PLAYER_DATA 0x002357A0u /* D_002357A0: the local players' PlayerData copies */
#define KEPT_SETTINGS 0x002359E0u    /* D_002359E0: the GameSettings copy */
#define KEEP_MARK 0x0024151Au        /* D_0024151A: func_00197548's byte */
#define KEEP_CLIENT 0x0024151Cu      /* D_0024151C: func_00197520's client */
#else
#define KEPT_PLAYER_DATA 0x00235920u /* rac3-decomp config/us/names.tsv */
#define KEPT_SETTINGS 0x00235B60u
#define KEEP_MARK 0x0024169Au
#define KEEP_CLIENT 0x0024169Cu
#endif
#define KEPT_SETTINGS_POINTER RAC3_MADDR(0x00241640u) /* D_00241640 */
#define KEPT_REMOVALS (RAC3_MADDR(0x00241640u) + 4u)  /* D_00241644, beside it on both */
#define PLAYER_DATA_BYTES 0x90u
#define SETTINGS_BYTES 0x1A4u
#define HERO_LOCAL 0x1A14u        /* a byte: this console's player */
#define HERO_NET 0x2558u          /* its NetPlayer */
#define NET_PLAYER_DATA 0x4u      /* the NetPlayer's PlayerData */
#define NET_PLAYER_REMOVAL 0x1A4u /* a short: removal pending (func_00199B78, func_00199BE8) */
#define KEPT_LOCAL_MAX 4
/* Level 39's place of the first; each map's copy of the engine has its own (OPENRAC_LDATA). */
#define LOST_CONNECTION_BOX RAC3_MADDR(0x00242A04u) /* D_L39_00242A04: the error box's flag */
#define HELP_TEXT RAC3_MADDR(0x001A5815u) /* D_001A5815: the options' HELPDESK TEXT, a byte */

static struct {
    int armed, active, count;
    gaddr net_player[KEPT_LOCAL_MAX];
} kept;

/* The room ends unplanned (mp_net_party_gone): keep this console's players if a match runs. */
void mp_net_dme_keep_players(void) {
    kept.armed = 1;
}

/* func_L39_005FBF18's first half: the copies and the mark. Sets kept.active when it applies. */
static void keep_players_begin(void) {
    const int armed = kept.armed;
    kept.armed = 0;
    kept.active = 0;
    kept.count = 0;
    if (!armed || !dme.joined || !dme.heroes_ready || !mp_net_map_players()
        || GREF(int32_t, NET_BLOCK + 0x170)) {
        return;
    }
    const gaddr box = OPENRAC_LDATA(39, (gaddr)LOST_CONNECTION_BOX);
    GREF(int32_t, box) = 1;
    GREF(uint8_t, HELP_TEXT) = 0;
    rac3_mp_log(
        "[info] rac3: online: the game's network-error box is up (0x%08X)\n", (unsigned)box
    );
    for (int slot = 0; slot < RAC3_ROOM_MAX && kept.count < KEPT_LOCAL_MAX; slot++) {
        const gaddr hero = rac3_mp_wide_hero(slot);
        const gaddr np =
            hero && GREF(uint8_t, hero + HERO_LOCAL) ? GREF(gaddr, hero + HERO_NET) : 0;
        const gaddr data = np ? GREF(gaddr, np + NET_PLAYER_DATA) : 0;
        if (data) {
            memcpy(
                G(KEPT_PLAYER_DATA + PLAYER_DATA_BYTES * kept.count), G(data), PLAYER_DATA_BYTES
            );
            kept.net_player[kept.count++] = np;
        }
    }
    if (!kept.count) {
        return;
    }
    const gaddr settings = GREF(gaddr, KEPT_SETTINGS_POINTER);
    if (settings && settings != KEPT_SETTINGS) {
        memcpy(G(KEPT_SETTINGS), G(settings), SETTINGS_BYTES);
        GREF(gaddr, KEPT_SETTINGS_POINTER) = KEPT_SETTINGS;
    }
    /* The settings' slots 8 and up go with the copy. */
    rac3_mp_wide_keep_settings();
    GREF(int32_t, KEEP_CLIENT) = GREF(int32_t, NET_BLOCK + 8);
    GREF(uint8_t, KEEP_MARK) = 1;
    kept.active = 1;
    rac3_mp_log(
        "[info] rac3: online: the room ended during the match; %d local player(s) play on "
        "offline\n",
        kept.count
    );
}

/* func_L39_005FBF18's second half, after the teardown: the mark cleared, offline and host set,
 * each local NetPlayer pointed at its copy with its removal cancelled. Returns nonzero when this
 * console plays on offline. */
static int keep_players_end(void) {
    if (!kept.active) {
        return 0;
    }
    kept.active = 0;
    GREF(uint8_t, KEEP_MARK) = 0;
    GREF(int32_t, KEEP_CLIENT) = -1;
    GREF(int32_t, NET_BLOCK + 0x170) = 1;
    GREF(uint8_t, NET_BLOCK + 0x168) = 1;
    for (int i = 0; i < kept.count; i++) {
        const gaddr np = kept.net_player[i];
        GREF(gaddr, np + NET_PLAYER_DATA) = KEPT_PLAYER_DATA + PLAYER_DATA_BYTES * i;
        if (GREF(int16_t, np + NET_PLAYER_REMOVAL)) {
            GREF(int16_t, np + NET_PLAYER_REMOVAL) = 0;
            if (GREF(int32_t, KEPT_REMOVALS) > 0) {
                GREF(int32_t, KEPT_REMOVALS)--;
            }
        }
    }
    return 1;
}

/* Mirror func_00171EE8. Fail a deferred join before discarding its callback, and report
 * departures at the old width before destroying the store and recycling the connection. */
void mp_net_dme_end(int error) {
    if (dme.join_due) {
        dme.join_due = 0;
        mp_net_dme_callback(dme.cb_joined, 12, 0, 0);
    }
    keep_players_begin();
    if (dme.joined) {
        mp_net_dme_report_members();
    }
    mp_net_scores_clear();
    mp_net_obj_reset();
    /* func_00195F98 adds the local console without a client event. On END
     * and link loss we can get here before func_00196038 clears its counts.
     * Retire the native rows too. The extra rows are in rac3_mp_wide_reset.
     * A kept console stays in its own list, as func_001970F8 leaves it. */
    if (dme.joined) {
        const int32_t me = GREF(int32_t, NET_BLOCK + 8);
        const int keep_me = kept.active && me >= 0;
        GREF(int32_t, NET_BLOCK + 8) = keep_me ? me : -1;
        GREF(int32_t, NET_BLOCK + 0x12C) = keep_me ? 1 : 0;
        GREF(int32_t, NET_BLOCK + 0x130) = 0;
        memset(G(NET_BLOCK + 0x148), 0, 8 * sizeof(int32_t));
        memset(G(NET_BLOCK + 0x6AD), 0, 8);
        if (keep_me) {
            GREF(int32_t, NET_BLOCK + 0x148) = me;
        }
        GREF(uint8_t, NET_BLOCK + 0x168) = 0;
        GREF(uint8_t, NET_BLOCK + 0x169) = 0;
        GREF(int32_t, NET_BLOCK + 0x16C) = keep_me ? me : -1;
    }
    const int offline = keep_players_end();
    if (dme.conn) {
        memset(G(dme.conn), 0, CONN_SIZE);
        GREF(int32_t, dme.conn + CONN_STATE) = 3;
        GREF(int32_t, dme.conn + CONN_MY_INDEX) = 0x100;
        GREF(int32_t, dme.conn + CONN_HOST_INDEX) = 0x100;
        memset(G(dme.buf), 0, DME_PACKET_MAX);
        memset(G(dme.args), 0, 0x20);
    }
    while (dme.first) {
        net_event* e = take_event(NULL);
        mp_net_drop(e->from, e->kind, e->channel, "teardown");
        free(e);
    }
    if (mp_net_log()) {
        for (int i = 0; i < 256; i++) {
            if (dme.received[i] || dme.sent[i] || dme.dropped_channel[i]) {
                rac3_mp_log(
                    "[info] rac3: channel gen=%u session=%d channel=%d sent=%u "
                    "received=%u dispatched=%u drops=%u peak=%u\n",
                    dme.generation,
                    srv.session,
                    i,
                    dme.sent[i],
                    dme.received[i],
                    dme.dispatched[i],
                    dme.dropped_channel[i],
                    dme.high_water
                );
            }
        }
    }
    dme = (struct net_dme_state){.conn = dme.conn,
                                 .buf = dme.buf,
                                 .args = dme.args,
                                 .generation = dme.generation + 1};
    dme_status(error);
    /* Playing on offline, a local player of slot 8 or up keeps its NetPlayer, settings and width. */
    if (offline) {
        rac3_mp_wide_play_offline();
    } else {
        rac3_mp_wide_reset();
    }
}

/* A slot in channel 0 and a console-local ordinal in channel 9 are different keys.
 * Other unreliable events are not snapshots. A forced reliable kind is never replaced. */
static int replacement_key(int flags, const uint8_t* p, size_t n) {
    if ((flags & 0x50) || n < 3 || p[0] != 2) {
        return -1;
    }
    if (p[1] == CHANNEL_PLAYER_STATE_STREAM) {
        return mp_validate_body(RELAY_ROOM_PACKET, flags, p, n, RAC3_ROOM_MAX)
                   ? (p[2 + 0x17] >> 1) & 1
                   : -1;
    }
    return p[1] == CHANNEL_PLAYER_STATE_CHANGE ? p[2] : -1;
}

/* Count loss at the decision point, including replacements and generation boundaries. */
void mp_net_drop(int32_t from, int kind, int channel, const char* reason) {
    if (!strcmp(reason, "malformed") || !strcmp(reason, "relay-format")
        || !strcmp(reason, "state-format") || !strcmp(reason, "relay-authority")
        || !strcmp(reason, "unknown-kind")) {
        mp_admin_invalid_relay(from, channel);
    }
    dme.drops++;
    if (channel >= 0 && channel < 256) {
        dme.dropped_channel[channel]++;
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[warning] rac3: drop gen=%u session=%d client=%d kind=%d channel=%d "
            "reason=%s total=%u\n",
            dme.generation,
            from,
            mp_net_room_index_of(from),
            kind,
            channel,
            reason,
            dme.drops
        );
    }
}

/* Detach before invoking guest code. Callbacks can end the whole generation. */
static net_event* take_event(net_event* previous) {
    net_event* e = previous ? previous->next : dme.first;
    if (previous) {
        previous->next = e->next;
    } else {
        dme.first = e->next;
    }
    if (dme.last == e) {
        dme.last = previous;
    }
    dme.bytes -= sizeof *e + e->len;
    dme.queued--;
    return e;
}

/* The partial frame has already reached TCP. Only whole, typed snapshots still waiting
 * behind it can be superseded. Preserve every intervening reliable boundary. */
void mp_net_replace_outgoing(int32_t target, int flags, const uint8_t* data, size_t length) {
    const int key = replacement_key(flags, data, length);
    if (key < 0) {
        return;
    }
    size_t remove = 0, bytes = 0;
    for (size_t at = srv.partial; at + 5 <= srv.out_len;) {
        reader r = {srv.out + at, srv.out_len - at};
        const size_t n = (uint32_t)mp_net_rd_i32(&r);
        if (!n || n > r.n) {
            return;
        }
        r.n = n;
        const int packet = mp_net_rd_u8(&r);
        const int state =
            packet == PACKET_RELAY_STATE && (uint32_t)mp_net_rd_i32(&r) == dme.state_generation;
        if (state) {
            mp_net_rd_i32(&r); /* Source sequence. */
        }
        if (packet == PACKET_RELAY || state) {
            const int32_t to = mp_net_rd_i32(&r);
            if (mp_net_rd_u8(&r) != RELAY_TYPED) {
                bytes = 0;
            } else {
                const int kind = mp_net_rd_u8(&r);
                if (kind & 0x50) {
                    bytes = 0;
                } else if (to == target && replacement_key(kind, r.p, r.n) == key
                           && r.p[1] == data[1]) {
                    remove = at;
                    bytes = 4 + n;
                }
            }
        } else {
            bytes = 0;
        }
        at += 4 + n;
    }
    if (bytes) {
        memmove(srv.out + remove, srv.out + remove + bytes, srv.out_len - remove - bytes);
        srv.out_len -= bytes;
        mp_net_drop(srv.session, RELAY_TYPED, data[1], "superseded-send");
    }
}

/* Append the newer sample at its own position. Neither spawn nor reliable fallback may be
 * crossed when superseding queued movement. */
static void replace_sample(const net_event* newer) {
    net_event *previous = NULL, *before = NULL, *old = NULL;
    for (net_event* e = dme.first; e; e = e->next) {
        if (e->party || (e->from == newer->from && (e->flags & 0x50))) {
            old = NULL;
        } else if (e->from == newer->from && e->channel == newer->channel && e->key == newer->key) {
            old = e;
            before = previous;
        }
        previous = e;
    }
    if (old) {
        mp_net_drop(old->from, old->kind, old->channel, "superseded");
        free(take_event(before));
    }
}

/* func_0014CB98 promotes large messages, and func_0016ACE0 selects the alternate
 * endpoint only with both reliable bits clear. Validate the pad before replacing anything. */
static int state_eligible(int flags, const uint8_t* data, size_t length) {
    return length >= 2 && length + 14 <= STATE_BODY_MAX && length - 2 < 511 && data[0] == 2
           && data[1] == CHANNEL_PLAYER_STATE_STREAM && !(flags & 0x50)
           && mp_validate_body(RELAY_ROOM_PACKET, flags, data, length, room.capacity);
}

/* A source sequence is shared across both seats and paths. Never let late TCP data evict
 * a newer queued sample of the same seat. Subtraction is modulo 2^32, including zero. */
static int state_accept(struct state_window* window, uint32_t sequence, int local) {
    const uint32_t delta = sequence - window->high;
    const uint32_t advance = sequence - window->latest[local];
    if ((window->locals & (1u << local)) && (!advance || advance > INT32_MAX)) {
        return 0;
    }
    if (!window->seen || (delta && delta <= INT32_MAX)) {
        window->seen = delta >= 64 ? 1 : (window->seen << delta) | 1;
        window->high = sequence;
    } else {
        const uint32_t age = window->high - sequence;
        if (age >= 64 || (window->seen & (UINT64_C(1) << age))) {
            return 0;
        }
        window->seen |= UINT64_C(1) << age;
    }
    window->latest[local] = sequence;
    window->locals |= 1u << local;
    return 1;
}

/* The original kind-1 envelope has no reliability bit. Treat it conservatively. Backpressure
 * leaves the complete frame (including its length) at the head of the link's receive buffer. */
static int enqueue(int packet, reader r, int udp) {
    const int state = packet == PACKET_RELAY_STATE;
    const uint32_t generation = state ? (uint32_t)mp_net_rd_i32(&r) : 0;
    const uint32_t sequence = state ? (uint32_t)mp_net_rd_i32(&r) : 0;
    const int party = packet == PACKET_PARTY;
    const int32_t from = party ? 0 : mp_net_rd_i32(&r);
    int kind = party ? 0 : mp_net_rd_u8(&r);
    const int fits = mp_net_relay_size(kind, r.n);
    int flags = 0x50;
    const int typed = kind == RELAY_TYPED;
    if (typed) {
        flags = mp_net_rd_u8(&r);
        kind = RELAY_ROOM_PACKET;
    }
    const int app = kind == RELAY_ROOM_PACKET;
    const int channel = app && r.n >= 2 ? r.p[1] : -1;
    if ((!party && (from <= 0 || !kind || !fits)) || (app && r.n < 2) || (party && !r.n)) {
        mp_net_drop(from, kind, channel, "malformed");
        return 1;
    }
    if (!room.in && !lobby.create_waiting && !lobby.join_waiting
        && !(party && r.p[0] == PARTY_INFO)) {
        mp_net_drop(from, kind, channel, "outside-room");
        return 1;
    }
    int client = -1;
    if (state) {
        const member* m = mp_net_room_member(from);
        if (!srv.state_relay || !generation || generation != dme.state_generation || !room.in || !m
            || m->excluded || m->away || from == srv.session || m->index < 0
            || m->index >= ROOM_MAX) {
            mp_net_drop(from, kind, channel, "state-generation-or-member");
            return 1;
        }
        if (!typed || !state_eligible(flags, r.p, r.n)) {
            mp_net_drop(from, kind, channel, "state-format");
            return 1;
        }
        client = m->index;
    } else if (!party && !mp_validate_body(kind, flags, r.p, r.n, RAC3_ROOM_MAX)) {
        mp_net_drop(from, kind, channel, "relay-format");
        return 1;
    }
    const size_t size = sizeof(net_event) + r.n;
    if (dme.bytes + size > DME_QUEUE_BYTES) {
        return 0;
    }
    net_event* e = malloc(size);
    if (!e) {
        return 0;
    }
    *e = (net_event){.party = party,
                     .from = from,
                     .kind = kind,
                     .flags = flags,
                     .state_generation = generation,
                     .state_sequence = sequence,
                     .since = mp_net_host_ms(),
                     .len = r.n,
                     .channel = channel,
                     .key = app ? replacement_key(flags, r.p, r.n) : -1};
    if (state) {
        /* Commit only once the queue owns storage. A retry must still be admissible. */
        const int fresh = state_accept(&dme.movement[client], sequence, e->key);
        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: state recv ms=%lld gen=%u session=%d client=%d local=%d "
                "seq=%u game=%u flags=%02x bytes=%zu via=%s fresh=%d\n",
                (long long)e->since,
                generation,
                from,
                client,
                e->key,
                sequence,
                (unsigned)r.p[24],
                flags,
                r.n,
                udp ? "udp" : "tcp",
                fresh
            );
        }
        if (!fresh) {
            mp_net_drop(from, kind, channel, "state-sequence");
            free(e);
            return 1;
        }
    }
    memcpy(e->bytes, r.p, r.n);
    if (channel >= 0) {
        dme.received[channel]++;
    }
    if (e->key >= 0) {
        replace_sample(e);
    }
    if (dme.last) {
        dme.last->next = e;
    } else {
        dme.first = e;
    }
    dme.last = e;
    dme.bytes += size;
    dme.queued++;
    if (dme.queued > dme.high_water) {
        dme.high_water = dme.queued;
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: queue gen=%u session=%d kind=%d flags=%02x channel=%d "
            "depth=%u bytes=%zu peak=%u\n",
            dme.generation,
            from,
            kind,
            flags,
            channel,
            dme.queued,
            dme.bytes,
            dme.high_water
        );
    }
    return 1;
}

/* TCP fallback carries exactly the same movement body as an authenticated datagram. */
int mp_net_enqueue(int packet, reader r) {
    return enqueue(packet, r, 0);
}

/* Only the game thread may resolve a session or invoke DME. Bound work per poll and
 * never let disposable samples consume the space reserved for a reliable head frame. */
void mp_net_drain_state(void) {
    uint8_t bytes[STATE_BODY_MAX];
    for (int i = 0; i < 256 && openrac_online.state_receive; i++) {
        unsigned dropped = 0;
        size_t n = openrac_online.state_receive(bytes, sizeof bytes, &dropped);
        if (dropped) {
            dme.state_drops += dropped;
            if (mp_net_log()) {
                rac3_mp_log(
                    "[warning] rac3: state inbox session=%d drops=%u total=%u\n",
                    srv.session,
                    dropped,
                    dme.state_drops
                );
            }
        }
        if (!n) {
            break;
        }
        if (n > sizeof bytes
            || dme.bytes + n + 2 * sizeof(net_event) + LINK_FRAME_MAX > DME_QUEUE_BYTES
            || !enqueue(PACKET_RELAY_STATE, (reader){bytes, n}, 1)) {
            mp_net_drop(srv.session, RELAY_TYPED, CHANNEL_PLAYER_STATE_STREAM, "state-capacity");
        }
    }
}

/* Old relays must not outrun the replacement membership snapshot. */
void mp_net_drop_queue(void) {
    while (dme.first) {
        free(take_event(NULL));
    }
    dme.state_generation = 0;
}

/* Only admission prerequisites may pass a frame which the older server relayed before its
 * sender's INFO/JOINED and SLOTS. Leave all application data in its original order. */
static int advance_membership(void) {
    net_event* previous = NULL;
    for (net_event* e = dme.first; e; e = e->next) {
        if (e->party) {
            /* A LEFT can free the slot named by the next SLOTS. Preserve
             * the server's own membership order when resolving an early
             * sender. Runnable game packets always go first in dme_deliver. */
            take_event(previous);
            reader r = {e->bytes, e->len};
            mp_net_on_party(&r);
            free(e);
            return 1;
        }
        previous = e;
    }
    return 0;
}

/* Bootstrap even in the lobby-only Medius pump. END before join must cancel that join. */
void mp_net_admit(void) {
    if (dme.joined) {
        return;
    }
    while ((!room.in || (dme.first && dme.first->party)) && advance_membership()) {
        /* The next membership event can complete the snapshot. */
    }
    if (room.in && !dme.joined) {
        for (net_event* e = dme.first; e; e = e->next) {
            if (e->party && (e->bytes[0] == PARTY_END || e->bytes[0] == PARTY_KICKED)) {
                mp_net_party_gone();
                return;
            }
        }
    }
}

/* func_L39_0066C110 queues creates, but func_L39_0066BBB8 runs them later. Check the
 * actual entity through func_L39_0066C1F0, immediately after the 0xE0-byte receive handler
 * on both discs.
 *
 * Game: the receive prepends a known unit's message to its inbox (func_L39_0066C370 on
 * unit + 0x38), and each unit's update walks that inbox from the head, applying every message
 * whose time has come (func_L40_0040B1D0 for the Ranger, for one). The sender sends from a
 * last-in-first-out queue, newest first (func_L39_0066BD80), and feeds its own console the same
 * messages in the same order through the same receive. A batch thus lands with its oldest
 * message at the head on every console, and is applied oldest first.
 *
 * Port: an update for a known unit is handed over at once, whatever its inbox holds. Holding it
 * until the inbox was empty applied each batch newest first on every console but the sender's,
 * so the others kept the batch's oldest state (a Ranger's target, a droid's attack) while the
 * sender kept its newest; and it stopped every later message for up to the message's 0.5 s lead. */
static int unit_ready(const net_event* e, gaddr handler) {
    const int op = get32(e->bytes + 2 + 8);
    const int uid = get32(e->bytes + 2 + 12);
    /* A peer can load first. A supported create waits for the local
     * class registration instead of losing the enemy on this console. */
    if (op == 0 && !mp_validate_unit_class(openrac_game_loaded_overlay(), get32(e->bytes + 22))) {
        return 0;
    }
    const gaddr unit = (gaddr)GFN(int (*)(int), handler + 0xE0u)(uid);
    if (op == 6) {
        return unit
               && !GREF(gaddr, unit + 0x38); /* func_L39_0066C650 also ignores an unknown UID. */
    }
    if (!unit && op == 2) {
        return 1; /* func_L39_0066BB58 cancels the pending create without a node. */
    }
    /* func_L39_0066C370 needs a node and its successor, even for a create. */
    const gaddr players = mp_net_map_players();
    const gaddr free_node = players ? GREF(gaddr, players + 0x140) : 0;
    if (!free_node || !GREF(gaddr, free_node + 0x84)) {
        return 0;
    }
    return unit || op == 0 || op == 3;
}

/* Resolve against this event's generation and the settings in effect at delivery,
 * including when a create or slot update passes a held movement sample. */
static int valid_sender(const net_event* e, const member* m) {
    return mp_validate_sender(e->kind, e->bytes, e->len, m->index, room.host == m->id);
}

/* A refused relay names its leading bytes, so a harness run can tell a forged
 * message from a legitimate one the rules do not yet describe. */
static void drop_refused(const net_event* e, const member* m, const char* reason) {
    mp_net_drop(e->from, e->kind, e->channel, reason);
    if (!mp_net_log()) {
        return;
    }
    char hex[2 * 48 + 1] = {0};
    const size_t n = e->len < 48 ? e->len : 48;
    for (size_t i = 0; i < n; i++) {
        snprintf(hex + 2 * i, 3, "%02x", e->bytes[i]);
    }
    rac3_mp_log(
        "[warning] rac3: refused session=%d client=%d host=%d kind=%d channel=%d bytes=%zu "
        "overlay=%d heroes=%d data=%s\n",
        e->from,
        m->index,
        room.host == m->id,
        e->kind,
        e->channel,
        e->len,
        openrac_game_loaded_overlay(),
        dme.heroes_ready,
        hex
    );
}

/* ---- Unit messages for a UID this console does not know ----
 *
 * Game: the channel 7 receive (func_L39_0066C110, L39_0066C038.c) keeps a message for a UID it
 * does not know only when it is a create or a group (onto the pending list) or a destroy (which
 * cancels a pending create, func_L39_0066BB58); any other kind is dropped, and a claim (type 6,
 * func_L39_0066C650) for an unknown UID is ignored. Messages are sent from a last-in-first-out
 * queue (func_L39_0066C2B8 pushes at the head, func_L39_0066BD80 sends five from the head every
 * 15th frame), so a backed-up sender sends a unit's destroy before the updates it queued for that
 * unit earlier. That happens when a client takes over a departed host's units (the hero destructor,
 * func_L39_00666E48, claims them all through func_L39_0066C5B0) and then destroys one.
 *
 * Port: unit_ready holds such a message at the head of the inbox while the unit's create may still
 * come (the create runs 500 ms after it is sent, and the same LIFO queue can send an update before
 * its create). A message whose create cannot come any more is dropped here as the game's receive
 * drops it: no create for its UID waits in the game's pending list (D_L39_0024CF64, players +
 * 0x144) or behind it in the inbox, and either this console applied a destroy of that UID or the
 * message has waited UNIT_CREATE_WAIT_MS. Held for ever it stopped the whole inbox (every member,
 * every channel) until the 30 s "unresolved" limit closed the link, and the teardown that followed
 * crashed (pf-h40: both clients left after the host's departure).
 *
 * Clients: every console drops the same stale messages, as the game's own receive would. */
#define UNIT_PENDING_HEAD 0x144u /* D_L39_0024CF64 less the map's players table, D_L39_0024CE20 */
#define UNIT_NODE_TYPE 0x08u     /* a receive node's message header: the type */
#define UNIT_NODE_UID 0x0Cu      /* the UID */
#define UNIT_NODE_NEXT 0x84u     /* the next node (the node's 128 data bytes come first) */
#define UNIT_NODES 100           /* func_L39_0066B700's receive pool */
#define UNIT_CREATE_WAIT_MS 1000 /* four of the sender's send rounds (15 frames each) */
#define UNIT_GONE_MAX 32         /* the destroys remembered */

/* The UIDs whose destroy this console applied last, newest at `next - 1`, for one match: a room can
 * play several, and each counts its units from the start. */
static struct {
    int32_t uid[UNIT_GONE_MAX];
    unsigned next, count;
    uint32_t generation, match;
} unit_gone;

static int unit_gone_current(void) {
    return unit_gone.generation == dme.generation && unit_gone.match == dme.state_generation;
}

/* Remembers that a destroy of `uid` was applied here. */
static void unit_destroyed(int32_t uid) {
    if (!unit_gone_current()) {
        memset(&unit_gone, 0, sizeof unit_gone);
        unit_gone.generation = dme.generation;
        unit_gone.match = dme.state_generation;
    }
    unit_gone.uid[unit_gone.next] = uid;
    unit_gone.next = (unit_gone.next + 1) % UNIT_GONE_MAX;
    if (unit_gone.count < UNIT_GONE_MAX) {
        unit_gone.count++;
    }
}

/* Nonzero when a destroy of `uid` was applied here in this match. */
static int unit_was_destroyed(int32_t uid) {
    if (!unit_gone_current()) {
        return 0;
    }
    for (unsigned i = 0; i < unit_gone.count; i++) {
        if (unit_gone.uid[i] == uid) {
            return 1;
        }
    }
    return 0;
}

/* Nonzero when the game's pending list holds a create of `uid` (func_L39_0066BBB8 runs it). */
static int unit_create_pending(int32_t uid) {
    const gaddr players = mp_net_map_players();
    gaddr node = players ? GREF(gaddr, players + UNIT_PENDING_HEAD) : 0;
    for (int n = 0; node && n < UNIT_NODES; n++) {
        if (GREF(int32_t, node + UNIT_NODE_TYPE) == 0
            && GREF(int32_t, node + UNIT_NODE_UID) == uid) {
            return 1;
        }
        node = GREF(gaddr, node + UNIT_NODE_NEXT);
    }
    return 0;
}

/* Nonzero when a create of `uid` waits in the inbox behind `held` (advance_dependency runs it).
 * Relay bodies are checked by mp_validate_body before they enter the inbox. */
static int unit_create_queued(const net_event* held, int32_t uid) {
    for (const net_event* e = held->next; e; e = e->next) {
        if (!e->party && e->channel == CHANNEL_UNIT_MESSAGE && e->bytes[0] == 2
            && get32(e->bytes + 10) == 0 && get32(e->bytes + 14) == uid) {
            return 1;
        }
    }
    return 0;
}

/* Nonzero when `e` (the inbox's head) is a unit message the game's receive would drop and whose
 * create cannot come any more (see above). */
static int unit_orphaned(const net_event* e) {
    if (e->channel != CHANNEL_UNIT_MESSAGE || e->bytes[0] != 2 || !dme.heroes_ready) {
        return 0;
    }
    const gaddr handler =
        GREF(gaddr, RAC3_MADDR(0x00241640u) - 0x1058u + 4u * CHANNEL_UNIT_MESSAGE);
    const int op = get32(e->bytes + 10);
    const int32_t uid = get32(e->bytes + 14);
    if (!handler || op == 0 || op == 2 || op == 3 || GFN(int (*)(int), handler + 0xE0u)(uid)) {
        return 0;
    }
    if (unit_create_pending(uid) || unit_create_queued(e, uid)) {
        return 0;
    }
    return unit_was_destroyed(uid) || mp_net_host_ms() - e->since > UNIT_CREATE_WAIT_MS;
}

/* func_00198D98 records receipt even when the map cannot consume a sample. Hold gameplay
 * frames until the map has installed its handlers and bound the participating heroes. */
static int app_ready(const net_event* e) {
    if (e->bytes[0] != 2 || e->channel >= 16) {
        return 1;
    }
    const gaddr table = RAC3_MADDR(0x00241640u) - 0x1058u; /* D_002405E8 */
    const gaddr handler = GREF(gaddr, table + 4u * e->channel);
    if (e->channel == CHANNEL_UNIT_MESSAGE) {
        return handler && dme.heroes_ready && unit_ready(e, handler);
    }
    if (e->channel != CHANNEL_MATCH_STATE) {
        return handler && dme.heroes_ready;
    }
    return 1;
}

/* func_0014CE48 saves the dispatcher result per transport. Use that result, not the
 * incidental return register of this translated void routine. */
static void deliver_app(const net_event* e, int src) {
    /* func_00152FB8 copies only the wire bytes into D_001A27C8. The pad
     * decoder reads 0x98 bytes there even when the next sample is short. */
    if (e->channel == CHANNEL_PLAYER_STATE_STREAM) {
        const gaddr scratch = GREF(gaddr, RAC3_MADDR(0x001A2A58u) - 0x290u);
        if (scratch) {
            memset(G(scratch), 0, 0x98);
        }
    }
    memcpy(G(dme.buf), e->bytes, e->len);
    GFN(void (*)(int, int, int, int, int), RAC3_MADDR(0x0014CE48u))(
        GREF(int32_t, dme.conn + CONN_SLOT), (int)dme.conn, src, (int)dme.buf, (int)e->len
    );
#ifdef RAC3_PAL
    const gaddr results = 0x001CF5E0u;
#else
    const gaddr results = 0x001CF760u;
#endif
    const int status = GREF(int32_t, results + 4);
    dme.delivered++;
    dme.dispatched[e->channel]++;
    if (e->channel == CHANNEL_UNIT_MESSAGE && e->bytes[0] == 2 && e->len >= 26
        && get32(e->bytes + 10) == 2) {
        unit_destroyed(get32(e->bytes + 14));
    }
    if (mp_net_log() && e->bytes[0] == 2 && e->len >= 26) {
        if (e->channel == CHANNEL_UNIT_MESSAGE) {
            rac3_mp_log(
                "[info] rac3: unit session=%d client=%d op=%d uid=%08x time=%d\n",
                e->from,
                src,
                get32(e->bytes + 10),
                (unsigned)get32(e->bytes + 14),
                get32(e->bytes + 18)
            );
        } else if (e->channel == CHANNEL_PLAYER_STATE_STREAM) {
            rac3_mp_log(
                "[info] rac3: movement session=%d client=%d local=%d sequence=%u "
                "ms=%lld gen=%u seq=%u\n",
                e->from,
                src,
                (e->bytes[25] >> 1) & 1,
                (unsigned)e->bytes[24],
                (long long)mp_net_host_ms(),
                e->state_generation,
                e->state_sequence
            );
        }
    }
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: dispatch session=%d client=%d channel=%d flags=%02x "
            "bytes=%zu result=%d count=%u\n",
            e->from,
            src,
            e->channel,
            e->flags,
            e->len,
            status,
            dme.delivered
        );
    }
    if (status) {
        mp_net_drop(e->from, e->kind, e->channel, "dispatcher");
        dme_status(12);
    }
}

#define END_MESSAGE_BYTES 0x68 /* channel 5's message */
#define END_MESSAGE_COMMAND 0x0C
#define END_MESSAGE_SCORES 0x82

/* func_L39_00670C50 sends the host's end command. The first eight
 * scores and their extension must reach the mode arrays in the same poll. */
static int match_end(const uint8_t* packet, size_t len) {
    return len == 2 + END_MESSAGE_BYTES && packet[0] == 2 && packet[1] == CHANNEL_MATCH_STATE
           && packet[2 + END_MESSAGE_COMMAND] == END_MESSAGE_SCORES;
}

void mp_net_scores_clear(void) {
    if (dme.scores.from) {
        mp_net_drop(dme.scores.from, RELAY_MATCH_END_WIDE, CHANNEL_MATCH_STATE, "end-incomplete");
        dme.scores.from = 0;
    }
}

/* A companion is the immediately preceding relay from the same host.
 * Other senders can interleave. A host, round or connection change cancels it. */
static int pair_scores(const net_event* e) {
    const int width = GAME_CLIENTS;
    const int end = e->kind == RELAY_ROOM_PACKET && match_end(e->bytes, e->len);
    if (dme.scores.from == e->from && !end) {
        mp_net_scores_clear();
    }
    if (e->kind != RELAY_MATCH_END_WIDE && (!end || width <= 8)) {
        return 1;
    }
    const int overlay = openrac_game_loaded_overlay();
    const int valid = width > 8 && width <= RAC3_ROOM_MAX && e->from == room.host
                      && mp_net_match_locked() && mp_net_map_players();
    const size_t bytes = width > 8 ? 9u * (width - 8) : 0;
    if (!end && valid && e->len == 1 + bytes && e->bytes[0] == width) {
        memcpy(dme.scores.data, e->bytes + 1, bytes);
        dme.scores.from = e->from;
        dme.scores.overlay = overlay;
        dme.scores.width = width;
        return 0;
    }
    if (end && valid && dme.scores.from == e->from && dme.scores.overlay == overlay
        && dme.scores.width == width) {
        dme.scores.from = 0;
        rac3_mp_wide_end_unpack(dme.scores.data, (int)bytes);
        return 1;
    }
    if (dme.scores.from == e->from) {
        mp_net_scores_clear();
    }
    mp_net_drop(e->from, e->kind, CHANNEL_MATCH_STATE, "end-pair");
    return 0;
}

/* A single delivery point for all relays, after the sender has an authoritative slot. */
static void deliver_event(net_event* e, member* m) {
    reader r = {e->bytes, e->len};
    if (m->excluded || m->away) {
        /* func_0019A6F8 replies JOIN_STARTED. Never insert this client in a live map. */
        if (room.host == srv.session && e->channel == CHANNEL_ROOM_JOIN_REQUEST) {
            const uint8_t answer[] = {2, CHANNEL_ROOM_JOIN_ANSWER, 4, 0, 0, 0};
            rac3_mp_net_room_send(m->id, RELAY_ROOM_PACKET, answer, sizeof answer);
        }
        mp_net_drop(e->from, e->kind, e->channel, "outside-match");
        return;
    }
    /* The party queue may contain an election before this relay. Check at
     * delivery so a newly elected host can send the first settings snapshot. */
    if (mp_net_host_only(e->kind) && m->id != room.host) {
        mp_net_drop(e->from, e->kind, e->channel, "host-only");
        return;
    }
    if (!valid_sender(e, m)) {
        drop_refused(e, m, "relay-authority");
        return;
    }
    /* A movement sample may arrive between two consecutive TCP records. */
    if (!e->state_generation && !pair_scores(e)) {
        return;
    }
    switch (e->kind) {
        case RELAY_ROOM_PACKET:
            deliver_app(e, m->index);
            break;
        case RELAY_KINDS:
            m->kinds = 1;
            if (m->id == room.host && r.n == 1 && r.p[0] == 1) {
                room.controls = 1;
            }
            break;
        case RELAY_REPLAY:
            mp_net_obj_send_all_to(e->from);
            break;
        case RELAY_OBJECT:
        case RELAY_OBJECT_RELEASE:
        case RELAY_OBJECT_WIDE:
            if (mp_net_obj_receive(e->kind, e->from, &r)) {
                mp_net_obj_reconcile();
            }
            break;
        case RELAY_ROOM_STATE:
        case RELAY_ROOM_REQUEST:
            rac3_room_receive(e->kind, e->from, e->bytes, (int)e->len);
            break;
        default:
            mp_net_drop(e->from, e->kind, -1, "unknown-kind");
            break;
    }
}

/* A lagging peer can send its PlayerData after another console has already begun sending
 * movement. A held packet must not block the very create or replay that would unblock it. */
static int advance_dependency(const net_event* held) {
    net_event* previous = dme.first;
    for (net_event* e = previous->next; e; e = e->next) {
        if (e->party) {
            if (!dme.heroes_ready || e->bytes[0] == PARTY_END || e->bytes[0] == PARTY_KICKED) {
                return advance_membership();
            }
            return 0;
        }
        member* m = mp_net_room_member(e->from);
        const int startup =
            !dme.heroes_ready
            && (e->kind == RELAY_OBJECT || e->kind == RELAY_REPLAY || e->kind == RELAY_OBJECT_WIDE
                || (e->channel == CHANNEL_SLOT_UPDATE && e->bytes[0] == 2));
        int create = 0;
        if (m && held->channel == CHANNEL_UNIT_MESSAGE && held->bytes[0] == 2
            && e->channel == CHANNEL_UNIT_MESSAGE && !m->away && !m->excluded && valid_sender(e, m)
            && get32(e->bytes + 14) == get32(held->bytes + 14) && dme.heroes_ready) {
            const gaddr handler = GREF(gaddr, RAC3_MADDR(0x00241640u) - 0x1058u + 7 * 4);
            const int op = get32(e->bytes + 10);
            if (handler && (op == 0 || op == 2)
                && (op == 2
                    || mp_validate_unit_class(openrac_game_loaded_overlay(), get32(e->bytes + 22)))
                && !GFN(int (*)(int), handler + 0xE0u)(get32(e->bytes + 14))) {
                if (op == 2 && get32(held->bytes + 10) != 0) {
                    /* Its scheduled create will be cancelled by the destroy.
                     * Retire only updates for that UID, preserving the destroy's position. */
                    mp_net_drop(held->from, held->kind, held->channel, "unit-cancelled");
                    free(take_event(NULL));
                    return 1;
                }
                create = op == 0 && app_ready(e);
            }
        }
        if (m && (startup || create)) {
            take_event(previous);
            deliver_event(e, m);
            free(e);
            return 1;
        }
        previous = e;
    }
    return 0;
}

/* Bound work per poll. Membership normally runs at the FIFO head, including a LEFT after
 * a final kill. Wait for map-side effects that cannot run until the next simulation step. */
static void dme_deliver(void) {
    unsigned budget = 256;
    while (dme.joined && dme.first && budget--) {
        net_event* e = dme.first;
        if (e->party) {
            advance_membership();
            continue;
        }
        if (e->state_generation && e->state_generation != dme.state_generation) {
            mp_net_drop(e->from, e->kind, e->channel, "state-retired");
            free(take_event(NULL));
            continue;
        }
        member* m = mp_net_room_member(e->from);
        if (!m) {
            int retired = 0;
            for (int i = 0; i < ROOM_MAX; i++) {
                retired |= dme.retired[i] == e->from;
            }
            if (retired) {
                mp_net_drop(e->from, e->kind, e->channel, "departed");
                free(take_event(NULL));
                continue;
            }
            if (advance_membership()) {
                continue;
            }
        }
        const int stale = e->channel >= 0 && e->channel < 16 && e->channel != CHANNEL_MATCH_STATE
                          && !dme.heroes_ready && GREF(gaddr, RAC3_MADDR(0x00241640u))
                          && !mp_net_match_locked() && !mp_net_map_players();
        if (m && !m->excluded && !m->away && e->kind == RELAY_ROOM_PACKET
            && (stale || (dme.heroes_ready && !valid_sender(e, m)))) {
            drop_refused(e, m, stale ? "stale-map" : "relay-authority");
            free(take_event(NULL));
            continue;
        }
        if (m && unit_orphaned(e)) {
            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: unit orphan session=%d op=%d uid=%08x time=%d waited=%d\n",
                    e->from,
                    get32(e->bytes + 10),
                    (unsigned)get32(e->bytes + 14),
                    get32(e->bytes + 18),
                    (int)(mp_net_host_ms() - e->since)
                );
            }
            mp_net_drop(e->from, e->kind, e->channel, "unit-orphan");
            free(take_event(NULL));
            continue;
        }
        if (!m || (!m->excluded && !m->away && e->kind == RELAY_ROOM_PACKET && !app_ready(e))) {
            if (m && advance_dependency(e)) {
                continue;
            }
            /* Count the wait from a runnable map, excluding the load itself.
             * An unresolved reliable dependency needs a fresh session. Never
             * silently continue with a missing unit. Teardown counts each drop. */
            if (m && !dme.heroes_ready) {
                e->since = mp_net_host_ms();
            } else if (mp_net_host_ms() - e->since > 30000) {
                const int unit = e->channel == CHANNEL_UNIT_MESSAGE && e->len >= 26;
                rac3_mp_log(
                    "[warning] rac3: unresolved session=%d channel=%d kind=%d op=%d uid=%08x\n",
                    e->from,
                    e->channel,
                    e->kind,
                    unit ? get32(e->bytes + 10) : -1,
                    unit ? (unsigned)get32(e->bytes + 14) : 0u
                );
                mp_net_link_close(&srv);
            }
            return;
        }
        take_event(NULL);
        deliver_event(e, m);
        free(e);
    }
}

/* func_L39_006D34D8 writes two distinct names and a four-character clan.
 * Only repair those fields. A byte scan can also match binary ratings and skins. */
static void repair_names(gaddr data, int len) {
    const int channel = GREF(uint8_t, data + 1);
    const int join = channel == CHANNEL_ROOM_JOIN_REQUEST;
    if (GREF(uint8_t, data) != 2 || (!join && channel != CHANNEL_SLOT_UPDATE)
        || len < 2 + (join ? 0x58 : 0x20)) {
        return;
    }
    const gaddr payload = data + 2;
    if (!join && GREF(uint8_t, payload + 6) >= 7) {
        return;
    }
    /* The class and channel prefix leaves this word two bytes off alignment. */
    const int value = get32(G(payload));
    const int count = join && value == 2 ? 2 : 1;
    for (int i = 0; i < count; i++) {
        const int local = join ? i : value;
        char* name = (char*)G(payload + (join ? 0x30 + 16 * i : 7));
        /* An older host shows this name as it is. The game has its memory card profile's here. */
        if (net_login.name[0]) {
            memset(name, 0, 16);
            snprintf(name, 16, local ? "%.13s 2" : "%.15s", net_login.name);
        }
        name[15] = 0;
        mp_text_name(name, 16, name, net_login.name);
    }
    char* clan = (char*)G(payload + (join ? 0x50 : 0x17));
    if (!memcmp(clan, "(nul", 4)) {
        memset(clan, 0, 4);
    }
    clan[4] = 0;
}

/* Unlike the guest's little-endian payload the relay header is in network byte order. */
static void state_word(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}

/* Build one envelope. A failed send or expired probe queues those same bytes on TCP.
 * The server translates for earlier recipients, including those without RELAY_KINDS. */
static int send_state(int32_t target, int flags, const uint8_t* data, size_t length) {
    uint8_t body[STATE_BODY_MAX];
    const uint32_t sequence = ++dme.state_sequence;
    state_word(body, dme.state_generation);
    state_word(body + 4, sequence);
    state_word(body + 8, (uint32_t)target);
    body[12] = RELAY_TYPED;
    body[13] = (uint8_t)flags;
    memcpy(body + 14, data, length);
    const int udp = openrac_online.state_send && openrac_online.state_send(body, length + 14);
    if (!udp) {
        if (srv.out_len) {
            mp_net_replace_outgoing(target, flags, data, length);
        }
        if (!mp_net_srv_room(length + 14)) {
            mp_net_drop(srv.session, RELAY_TYPED, CHANNEL_PLAYER_STATE_STREAM, "state-send");
            return 12;
        }
        mp_net_srv_begin(PACKET_RELAY_STATE, -1);
        mp_net_srv_bytes(body, length + 14);
        mp_net_srv_end();
        if (!srv.stream) {
            mp_net_drop(srv.session, RELAY_TYPED, CHANNEL_PLAYER_STATE_STREAM, "state-link");
            return 12;
        }
    }
    dme.sent[CHANNEL_PLAYER_STATE_STREAM]++;
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: state send ms=%lld gen=%u session=%d client=%d to=%d local=%d "
            "seq=%u game=%u flags=%02x bytes=%zu via=%s\n",
            (long long)mp_net_host_ms(),
            dme.state_generation,
            srv.session,
            mp_net_room_index_of(srv.session),
            target,
            (data[25] >> 1) & 1,
            sequence,
            (unsigned)data[24],
            flags,
            length,
            udp ? "udp" : "tcp"
        );
    }
    return 0;
}

/* Relays the game's DME packet of `len` bytes at `data` to client index `dest`, or with -1 or
 * 0xFFFE to every other member. Returns 0. */
static int dme_relay(int flags, int dest, gaddr data, int len) {
    /* A packet goes only to a room on a live link, and only if it fits a relay frame. */
    if (mp_resume_active() && room.in) {
        return 0;
    }
    if (srv.stream == NULL || !room.in || len < 2 || len > DME_PACKET_MAX) {
        mp_net_drop(srv.session, RELAY_ROOM_PACKET, -1, "no-connection");
        return 8;
    }

    int32_t target = 0;

    /* DME's "every other member" comes as -1 or 0xFFFE, and both are kept as 0xFFFE. */
    if (dest == -1) {
        dest = 0xFFFE;
    }

    dest &= 0xFFFF;

    /* There is no DME server here, so a packet to it is dropped. */
    if (dest == 0xFFFF) {
        mp_net_drop(srv.session, RELAY_ROOM_PACKET, GREF(uint8_t, data + 1), "no-server");
        return 23;
    }

    /* A packet to one client goes to that member's session id; a target of 0 is every other
     * member. */
    if (dest != 0xFFFE) {
        const member* m = mp_net_room_member_at(dest);

        /* A client index no member has is dropped. */
        if (!m || m->away || m->excluded) {
            mp_net_drop(srv.session, RELAY_ROOM_PACKET, GREF(uint8_t, data + 1), "no-target");
            return 21;
        }

        target = m->id;
    }

    /* Both func_0014C950 and func_0014CAB8 suppress self sends. State 17 writes the
     * host's own loaded states directly. */
    if (target == srv.session) {
        return 0;
    }

    /* The guest passes kind as s8. In particular 0xC0 must stay on TCP. */
    flags = (uint8_t)flags;
    if (srv.state_relay && dme.state_generation && state_eligible(flags, G(data), (size_t)len)) {
        return send_state(target, flags, G(data), (size_t)len);
    }

    /* A full inbox entry leaves no byte for flags. A RELAY_STATE server can
     * strip them for legacy recipients after checking reliability, so a
     * single older peer cannot make a forced 0xC0 send replaceable. */
    int typed = len < DME_PACKET_MAX;
    for (int i = 0; !srv.state_relay && i < room.count; i++) {
        const member* m = &room.m[i];
        if ((!target || m->id == target) && m->id != srv.session && !m->away && !m->excluded
            && !m->kinds) {
            typed = 0;
        }
    }
    if (typed && srv.out_len) {
        mp_net_replace_outgoing(target, flags, G(data), (size_t)len);
    }
    if (!mp_net_srv_room((size_t)len + 8)) {
        mp_net_drop(srv.session, RELAY_ROOM_PACKET, GREF(uint8_t, data + 1), "send-capacity");
        return 12;
    }

    repair_names(data, len);

    /* The match's end (channel 5, command 0x82: the scores of the game's eight slots) is followed
     * by the others' in a wide room: they go first, so a console has them before the message. */
    const int final = match_end(G(data), (size_t)len);
    uint8_t wide[(RAC3_ROOM_MAX - 8) * 9];
    int n = 0;
    if (GAME_CLIENTS > 8 && final) {
        n = rac3_mp_wide_end_pack(wide, (int)sizeof wide);
        if (room.host != srv.session || n != 9 * (GAME_CLIENTS - 8)
            || !mp_net_srv_room((size_t)n + len + 24)) {
            mp_net_drop(srv.session, RELAY_MATCH_END_WIDE, CHANNEL_MATCH_STATE, "end-send");
            return 12;
        }
        mp_net_srv_begin(PACKET_RELAY, -1);
        mp_net_srv_i32(target);
        mp_net_srv_u8(RELAY_MATCH_END_WIDE);
        mp_net_srv_u8(GAME_CLIENTS);
        mp_net_srv_bytes(wide, (size_t)n);
        mp_net_srv_end();
    }

    mp_net_srv_begin(PACKET_RELAY, -1);
    mp_net_srv_i32(target);
    mp_net_srv_u8(typed ? RELAY_TYPED : RELAY_ROOM_PACKET);
    if (typed) {
        mp_net_srv_u8(flags);
    }
    mp_net_srv_bytes(G(data), (size_t)len);
    mp_net_srv_end();
    if (srv.stream == NULL) {
        mp_net_drop(srv.session, RELAY_ROOM_PACKET, GREF(uint8_t, data + 1), "send-link");
        return 12;
    }
    /* Keep the relay pair adjacent. The observation follows exactly the bytes sent. */
    if (final && !target) {
        mp_net_results_end(flags, G(data), (size_t)len, wide, (size_t)n);
    }
    dme.sent[GREF(uint8_t, data + 1)]++;

    /* The packet is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: online: room send to %d: class %d id %d, %d bytes "
            "session=%d flags=%02x typed=%d via=tcp ms=%lld\n",
            dest == 0xFFFE ? -1 : dest,
            GREF(uint8_t, data),
            GREF(uint8_t, data + 1),
            len,
            srv.session,
            flags,
            typed,
            (long long)mp_net_host_ms()
        );

        /* Channel 5 messages also have their first 26 bytes logged. */
        if (GREF(uint8_t, data + 1) == 5 && len >= 26) {
            rac3_mp_log("[info] rac3: online: channel 5 sent:");

            /* The message's first 26 bytes are logged, as hex. */
            for (int k = 0; k < 26; k++) {
                rac3_mp_log(" %02x", GREF(uint8_t, data + (gaddr)k));
            }

            rac3_mp_log("\n");
        }
    }

    return 0;
}

/* ---- DME ---- */

/* The vblank count (0x00241704) of the network's vblank handler 0x0019BC10, which the talking flag
 * (app id 19) sends on at every 60th: the handler is installed with the voice code, which the port
 * does not start, so the count follows the host's clock at 60 a second while nothing else moves it. */
#ifdef RAC3_PAL
#define NET_VBLANKS 0x00241704u /* $gp - 0x68BC */
#else
#define NET_VBLANKS 0x00241884u
#endif

int mp_func_L39_0067CEA0(void);

/* Sets the network's vblank count from the host's clock, at 60 a second, while nothing else writes
 * it. */
static void vblank_count(void) {
    static int32_t written;
    const int32_t now = (int32_t)((int64_t)mp_func_L39_0067CEA0() * 60 / 1000);

    /* The count is moved only if it still holds the last value written here, so a running handler
     * wins. */
    if (GREF(int32_t, NET_VBLANKS) == written) {
        written = now;
        GREF(int32_t, NET_VBLANKS) = now;
    }
}

/* dme_get_time(out): the room's clock in milliseconds, which the net tick (0x001959F8) copies to
 * net + 0x128 each frame and the start barrier of a map compares with GameSettings +0x170 and
 * +0x174. DME's own (0x0014C6B0) is synchronised by its server; here it is the OpenRAC server's
 * clock, the same on every console of the room.
 *
 * Replaces the game's func_0014B008 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014B008(gaddr out) {
    if (!out) {
        return 23;
    }
    const int64_t now = mp_net_host_ms();
    int64_t ms = server_clock.known ? now + server_clock.offset : now;
    if (room.in) {
        ms -= room.origin;
    } else {
        ms &= 0x3FFFFFFF;
    }
    if (ms < server_clock.last) {
        ms = server_clock.last;
    }
    server_clock.last = ms;
    GREF(int32_t, (gaddr)out) = (int32_t)ms;
    return 0;
}

/* The kernel library's timer alarm (ticks, handler, argument): the handler runs as
 * handler(id, 0, 0, argument) once the ticks are past. The port runs no timer interrupt, so the
 * handler runs at once. The network's vblank timer (0x0019BC10) arms one each vblank with a count of
 * sub-ticks that its handler 0x0019BCD0 counts down by arming the next; the voice stop at START
 * (0x0019BF20, from L39_006C4448) waits in a loop for that count (0x002416E4) to reach 0, which
 * without this never happens. The chain is as long as the count (6), so the recursion is short.
 *
 * Replaces the game's func_0012E3E8 (rac3-decomp, src/mp_core/kernel/alarm.c). */
int mp_func_0012E3E8(int ticks, int handler, int argument) {
    static int32_t next_id;

    (void)ticks;
    const int32_t id = ++next_id & 0x7FFFFFFF;

    /* An alarm with no handler has nothing to run. */
    if (handler == 0) {
        return id;
    }

    GFN(int (*)(int, int, int, int), (gaddr)handler)(id, 0, 0, argument);

    return id;
}

/* DME's send of one message (kind, conn, dest, class, id, len, data), through the server (0x0014CAB8)
 * or to a peer (0x0014C950): its internal messages and the net objects' too. To the room. */
int mp_net_dme_send_one(int flags, int dest, int cls, int id, int len, int data) {
    static gaddr buf;

    /* A message too long for the buffer and its two header bytes is dropped. */
    if (!data || len <= 0 || len > DME_PACKET_MAX - 2) {
        mp_net_drop(srv.session, RELAY_ROOM_PACKET, id, "send-length");
        return 23;
    }

    /* The guest buffer is made on the first send and kept. */
    if (buf == 0) {
        buf = openrac_guest_static(DME_PACKET_MAX);
    }

    GREF(uint8_t, buf) = (uint8_t)cls;
    GREF(uint8_t, buf + 1) = (uint8_t)id;
    memcpy(G(buf + 2), G(data), (size_t)len);

    return dme_relay(flags, dest, buf, len + 2);
}

/* Stands in for DME's set timeouts: the room has no timeouts of DME's to set, so it returns 0.
 *
 * Replaces the game's func_0014AAB0 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014AAB0(gaddr conn, int a, int b) {
    (void)conn;
    (void)a;
    (void)b;
    return 0;
}

/* dme_send_app(kind, conn, dest, id, len, data): the app message [2][id][data] to the room.
 *
 * Replaces the game's func_0014AD08 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014AD08(signed char kind, gaddr conn, int dest, int id, int len, gaddr data) {
    (void)conn;
    /* func_0014CB98 forces reliable fragments. TCP carries the whole message here. */
    return mp_net_dme_send_one(len >= 511 ? kind | 0x50 : kind, dest, 2, id, len, data);
}

/* dme_connect_world(params, out): the room's connection, connected at once.
 *
 * Replaces the game's func_0014ADD0 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014ADD0(gaddr params, gaddr out) {
    (void)params;

    if (!out || !room.in || srv.stream == NULL || mp_net_room_index_of(srv.session) < 0
        || dme.connected) {
        return 8;
    }
    dme_status(0);
    /* The connection's guest memory is made on the first connect and kept. */
    if (dme.conn == 0) {
        dme.conn = openrac_guest_static(CONN_SIZE);
        dme.args = openrac_guest_static(0x20);
        dme.buf = openrac_guest_static(DME_PACKET_MAX);
    }

    memset(G(dme.conn), 0, CONN_SIZE);
    GREF(int32_t, dme.conn + CONN_STATE) = 1;
    GREF(int32_t, dme.conn + CONN_SLOT) = 1;
    GREF(int32_t, dme.conn + CONN_TRANSPORT) = 1;
    mp_net_dme_conn_refresh();
    dme.connected = 1;
    dme.joined = 0;
    memset(dme.reported, 0, sizeof dme.reported);
    rac3_mp_wide_reset();
    memset(G(out), 0, 0xC);
    GREF(int32_t, out + 8) = (int32_t)dme.conn;
    rac3_mp_log(
        "[info] rac3: online: game room connection (party %s)\n", room.in ? room.code : "none"
    );

    return 0;
}

/* Writes this console's DME client index to `out`, or 0x100 before the room's connection exists.
 *
 * Replaces the game's func_0014AF70 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014AF70(gaddr out, gaddr conn) {
    (void)conn;
    GREF(int32_t, out) = dme.connected ? GREF(int32_t, dme.conn + CONN_MY_INDEX) : 0x100;
    return 0;
}

/* Writes DME's connect status to `status`: ready (1), closed (3) or idle (0).
 *
 * Replaces the game's func_0014B040 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014B040(gaddr status, gaddr conn) {
    (void)conn;
    GREF(int32_t, status) = dme.connected ? 1 : (dme.conn ? 3 : 0);
    return 0;
}

/* The EE's timer 1 (BUSCLK/256, 576 ticks/ms) feeds the map frame counter.
 * The online deadlines use the distinct DME clock at net + 0x128. Feed this
 * register only at blank, after the map's end-of-frame catch-up check. */
#define T1_COUNT 0x10000800u

/* Adds the time since the last call to the EE's timer 1 count, in its ticks, while a match runs. */
static void timer1_feed(void) {
    static int64_t start, fed;
    const int64_t now = mp_net_host_ms();
    /* Only in a running match (the host's slot is at state 8, the map loaded and its start barrier open):
     * the staging and the map's wait for the others' loads run the game's own timeouts (5.4 s to report)
     * on this clock, which a console loading a map slowly would trip, and the menus' timing stays what
     * it was. */
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));

    /* Outside a running match the clock is reset and left alone. */
    if (gs == 0 || (dme.joined && !dme.heroes_ready) || GREF(int16_t, gs + 0xF0u) != 8) {
        start = 0;
        fed = 0;
        return;
    }

    /* The first call of a match starts its clock. */
    if (start == 0) {
        start = now;
    }

    const int64_t due = (now - start) * 576 - fed;

    /* Only time not yet fed goes in, and the count stays at most 16 bits. */
    if (due > 0) {
        const uint32_t value = GREF(uint32_t, T1_COUNT) & 0xFFFF;
        const uint32_t room_left = 0xFFFF - value;
        const uint32_t credit = due > room_left ? room_left : (uint32_t)due;
        fed += credit;
        GREF(uint32_t, T1_COUNT) = value + credit;
    }
}

void rac3_mp_dpad_update(void); /* mp_fixes.c */

/* sceGsSyncV (the library's, game_lib.h): the port's tick, then timer 1's count of the time it took.
 *
 * Replaces the game's func_00139E08 (rac3-decomp, src/mp_core/gs/gs_put_draw_env.c). */
int mp_func_00139E08(void) {
    mp_net_link_flush(&hub);
    mp_net_link_flush(&srv);
    rac3_mp_dpad_update();
    const int field = openrac_lib_sceGsSyncV(0);

    timer1_feed();
    return field;
}

/* dme_update: the server's packets, the session's callbacks and the room's messages.
 *
 * Replaces the game's func_0014B118 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014B118(void) {
    mp_net_pump();
    return mp_net_dme_step();
}

/* Shared with the two Medius updates that also poll DME. */
int mp_net_dme_step(void) {
    vblank_count();

    /* func_0019A6F8 checks this even when the guest arrays hold more than the room. */
    if (dme.joined) {
        GREF(int32_t, NET_BLOCK + 0x134u) = room.capacity;
    }

    mp_net_obj_reconcile();
    dme_deliver();

    /* The room's writes into the settings go out with this update's changes. */
    if (dme.joined) {
        mp_net_party_frame();
        rac3_room_frame();
        mp_net_obj_reconcile();
    }

    mp_net_obj_send_changes();

    return dme.error;
}

/* func_0014B1B8 leaves the session. The server must receive LEAVE exactly once. */
int mp_func_0014B1B8(gaddr conn) {
    if ((gaddr)conn == dme.conn && dme.conn) {
        mp_net_party_leave();
        dme_status(0);
    }
    return 0;
}

/* func_0014B218 also runs on a lobby handle, which does not own the world. */
int mp_func_0014B218(gaddr conn) {
    return mp_func_0014B1B8(conn);
}

/* dme_join_session(params, out): joined at the next update, with the game's callbacks for the
 * join (+0x20), each client (+0x28) and the host (+0x30).
 *
 * Replaces the game's func_0014B448 (rac3-decomp, src/mp_core/dme/api.c). */
int mp_func_0014B448(gaddr params, gaddr out) {
    (void)out;
    if (!params || !room.in || !dme.connected || dme.joined || dme.join_due) {
        return 8;
    }
    dme.cb_joined = GREF(int32_t, params + 0x20);
    dme.cb_client = GREF(int32_t, params + 0x28);
    dme.cb_host = GREF(int32_t, params + 0x30);
    dme.join_due = 1;

    return 0;
}

/* Stands in for DME's send of one message through the server: it goes to the room.
 *
 * Replaces the game's func_0014CAB8 (rac3-decomp, src/mp_core/dme/connection.c). */
int mp_func_0014CAB8(signed char kind, gaddr conn, int dest, int cls, int id, int len, gaddr data) {
    (void)conn;
    return mp_net_dme_send_one(kind, dest, cls, id, len, data);
}

/* Stands in for DME's send of one message to a peer: it goes to the room.
 *
 * Replaces the game's func_0014C950 (rac3-decomp, src/mp_core/dme/connection.c). */
int mp_func_0014C950(signed char kind, gaddr conn, int dest, int cls, int id, int len, gaddr data) {
    (void)conn;
    return mp_net_dme_send_one(kind, dest, cls, id, len, data);
}

/* Writes the host's DME client index to `out`, or 0 before the room's connection exists.
 *
 * Replaces the game's func_0016EFB0 (rac3-decomp, src/mp_core/dme/object_type.c). */
int mp_func_0016EFB0(gaddr out, gaddr conn) {
    (void)conn;
    GREF(int32_t, out) = dme.conn != 0 ? GREF(int32_t, dme.conn + CONN_HOST_INDEX) : 0;
    return 0;
}
