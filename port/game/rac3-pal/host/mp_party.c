/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The room's party as the server reports it: its members, their DME client indices, the host and
 * the room's slots (the Server's PARTY_* packets, MP_PROTOCOL.md layer 1).
 *
 * Owns `room`. The lobby (mp_lobby.c) and the DME client (mp_dme.c) read it; mp_room.c, the room's
 * screens, reads it through the rac3_mp_net_* accessors of mp_net.c. Leaves out what the party
 * lists to the game's lobby (mp_lobby.c) and the objects the room shares (mp_netobj.c). */

#include "mp_chat_feed.h"
#include "mp_custom_map.h"
#include "mp_late.h"
#include "mp_net_internal.h"
#include "mp_replay.h"
#include "mp_text.h"
#include "openrac/game_host.h"

struct net_room_state room;

/* Returns the room's member with the server's session id `id`, or NULL. */
member* mp_net_room_member(int32_t id) {
    /* The room is small, so its members are searched in order. */
    for (int i = 0; i < room.count; i++) {
        /* The server's session id is the member's key. */
        if (room.m[i].id == id) {
            return &room.m[i];
        }
    }

    return NULL;
}

/* Returns the room's member with the DME client index `index`, or NULL. */
member* mp_net_room_member_at(int index) {
    /* The room is small, so its members are searched in order. */
    for (int i = 0; i < room.count; i++) {
        /* The DME client index is the game's name for the member. */
        if (room.m[i].index == index) {
            return &room.m[i];
        }
    }

    return NULL;
}

/* INFO and JOINED supply identities only. Keep them private until SLOTS supplies a complete
 * bijection. Both an older server and an atomic join can split those frames across polls. */
static struct net_room_state pending;

/* Replay a host election observed through the rebind snapshot. */
static void elect_host(int32_t id, int32_t epoch);

static struct {
    int32_t id[ROOM_MAX];
    int count, capacity;
} slots;

/* Append a pending member without publishing an index to any guest or native reader. */
static int room_add(int32_t id, const char* name) {
    if (id <= 0 || pending.count >= ROOM_MAX) {
        return 0;
    }

    for (int i = 0; i < pending.count; i++) {
        if (pending.m[i].id == id) {
            return 0;
        }
    }

    member* m = &pending.m[pending.count++];

    memset(m, 0, sizeof *m);
    m->id = id;
    m->index = -1;
    mp_chat_name(m->name, sizeof m->name, name);

    return 1;
}

/* The server's label of the player with session `id`, from its latest roster. An account can get its
 * name while its player is online. */
void mp_net_player_label(int32_t id, const char* label) {
    member* m = mp_net_room_member(id);
    char name[33];

    if (m && label[0]) {
        snprintf(m->name, sizeof m->name, "%s", label);
    }

    mp_text_account(name, sizeof name, label);

    /* This player logged in without a name and has one now. */
    if (id == srv.session && !strncmp(net_login.name, "Player #", 8)
        && strncmp(name, "Player #", 8)) {
        snprintf(net_login.name, sizeof net_login.name, "%s", name);
        snprintf(lobby.name, sizeof lobby.name, "%s", name);
    }
}

/* Returns the DME client index of the member with session id `id`, or -1 when it is not in the
 * room. */
int mp_net_room_index_of(int32_t id) {
    const member* m = mp_net_room_member(id);

    return m != NULL ? m->index : -1;
}

/* Returns member `m`'s id as the game knows it (above). */
int32_t mp_net_member_game_id(const member* m) {
    /* A game server named directly: the sessions are the game's ids. */
    if (net_login.direct) {
        return m->id;
    }

    /* Staging matches this row to the id in the Medius login reply. */
    if (m->id == srv.session) {
        return mp_net_login_id();
    }

    return MEMBER_SESSION_IDS | m->id;
}

/* Close the generation on every exit, including exits with no further DME updates. */
static void party_end(int error) {
    mp_replay_forget();
    mp_chat_end_feed();
    openrac_online.voice.game_muted = 0;
    memset(&pending, 0, sizeof pending);
    memset(&slots, 0, sizeof slots);
    mp_net_heartbeat_pause();
    room.in = 0;
    room.count = 0;
    mp_net_dme_end(error);
    memset(&room, 0, sizeof room);
    lobby.create_echo = 0;
    lobby.own_valid = 0;
    server_clock.last = 0;
    mp_custom_left();
    rac3_room_frame();

    /* A match that plays on offline keeps the room's width (rac3_mp_wide_play_offline). */
    if (!rac3_mp_wide_offline()) {
        rac3_mp_wide_set_slots(8);
    }
}

/* Refused admission must not leave early relays or a wide table active. */
void mp_net_party_cancel(void) {
    if (!room.in) {
        if (pending.count && srv.stream != NULL) {
            mp_net_srv_begin(PACKET_PARTY, PARTY_LEAVE);
            mp_net_srv_end();
        }

        party_end(0);
    }
}

/* Cancel a reservation even if the party snapshot has not arrived yet. */
void mp_net_party_cancel_match(void) {
    if (!room.in && !pending.count && srv.stream) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LEAVE);
        mp_net_srv_end();
    }

    mp_net_party_cancel();
}

/* An unexpected end is terminal for the game connection, even with a join pending. */
void mp_net_party_gone(void) {
    /* A terminal reply can follow INFO before SLOTS or clock sync. Fail
     * the Medius request now. Its failure path also retires the generation. */
    if (!room.in && lobby.join_waiting) {
        mp_net_lobby_reply_join(M_GAME_NOT_FOUND, get32(lobby.join_req + 0x28));
    } else if (!room.in && lobby.create_waiting) {
        mp_net_lobby_reply_create_failed();
    } else if (room.in || dme.connected || pending.count || dme.first) {
        /* func_L39_005FBF18 plays a failed match on offline; the teardown keeps the local players. */
        mp_net_dme_keep_players();
        party_end(dme.connected ? 12 : 0);
    }
}

/* Also used by the presence update when the lobby exits before DME has connected. */
void mp_net_party_leave(void) {
    if (room.in && srv.stream != NULL) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LEAVE);
        mp_net_srv_end();
    }

    if (room.in || dme.connected) {
        party_end(0);
    }
}

/* Offer live successors in stable slot order. This agrees with the server's
 * fallback election even when a smaller client number was recently reused. */
void mp_net_party_successors(void) {
    if (!room.in || room.host != srv.session || srv.stream == NULL) {
        return;
    }

    int32_t next[ROOM_MAX];
    int n = 0;

    for (int i = 0; i < room.capacity; i++) {
        const member* m = mp_net_room_member_at(i);

        if (m && m->id != room.host && !m->away && !m->excluded && !m->late) {
            next[n++] = m->id;
        }
    }

    mp_net_srv_begin(PACKET_PARTY, PARTY_HOST_CHANGED);
    mp_net_srv_u8(0);
    mp_net_srv_u8(n);

    for (int i = 0; i < n; i++) {
        mp_net_srv_i32(next[i]);
    }

    mp_net_srv_end();
}

/* func_0019A6F8 refuses new players at START. Preserve this boundary even while
 * the map changes and its handlers are uninstalled. */
int mp_net_match_locked(void) {
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));

    return room.started || (gs && GREF(int16_t, gs + 0xF0) >= 7);
}

/* Every pending admission must finish before the host freezes the roster. */
int mp_net_party_ready(void) {
    if (pending.count || !room.in || !dme.joined) {
        return 0;
    }

    for (int i = 0; i < room.count; i++) {
        if (room.m[i].away && !room.m[i].excluded) {
            return 0;
        }
    }

    return 1;
}

/* Unknown opcodes disconnect older servers. A slot on JOINED or a capacity
 * on SLOTS identifies the server that understands PARTY_STATE. */
static void publish_match(void) {
    if (room.host != srv.session) {
        return;
    }

    if (room.controls) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_STATE);
        mp_net_srv_u8(room.started);
        mp_net_srv_u8(room.open);
        mp_net_srv_end();
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: match host=%d started=%d open=%d controls=%d\n",
            room.host,
            room.started,
            room.open,
            room.controls
        );
    }

    lobby.own.status = room.started ? 2 : 1;

    /* STATE already hides a started match. Save the party budget for LOADING. */
    if (!room.controls || !room.started) {
        mp_net_lobby_send_advert();
    }
}

/* Flush the start before the blocking loader. The heartbeat covers older servers
 * and a rate-limited request. TIME alone does not end every server's override. */
void mp_net_loading(int active) {
    if (!room.in || !srv.stream || room.loading == active) {
        return;
    }

    room.loading = active;

    if (room.controls) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LOADING);
        mp_net_srv_u8(0);
        mp_net_srv_u8(active ? 120 : 0);
        mp_net_srv_end();
    }

    mp_net_link_flush(&srv);

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: loading session=%d client=%d active=%d controls=%d\n",
            srv.session,
            mp_net_room_index_of(srv.session),
            active,
            room.controls
        );
    }
}

/* Poll the game's actual START sentinel, including the path through the stock GUI. */
void mp_net_party_frame(void) {
    const gaddr gs = GREF(gaddr, RAC3_MADDR(0x00241640u));

    if (!room.in || !gs) {
        return;
    }
    /* The START sentinel stays up through Game Over, back in the menu level, until the room
     * returns to staging; the match itself ended with its map. Integrity challenges need the map
     * (mp_net_integrity_ready), so a match left STARTED there would be voted out as missing. */
    const int overlay = openrac_game_loaded_overlay();
    const int state = GREF(int16_t, gs + 0xF0) >= 7;

    room.played = state && (room.played || (overlay >= 40 && overlay <= 55));
    const int started = state && !(room.played && (overlay < 40 || overlay > 55));
    const int changed = started != room.started;

    room.started = started;

    if (!started && changed) {
        memset(&room.results, 0, sizeof room.results);
        memset(&room.integrity, 0, sizeof room.integrity);

        /* A host elected in play kept its original hero slot. Staging
         * needs its primary player in slot zero for the next countdown. */
        if (room.host == srv.session) {
            rac3_room_host_changed(0);
        }

        for (int i = 0; i < room.count; i++) {
            room.m[i].late = 0;

            if (!room.m[i].away && room.m[i].excluded) {
                room.m[i].excluded = 0;
                mp_net_dme_report_members();
                mp_net_obj_send_all_to(room.m[i].id);
            }
        }
    }

    /* The server lets players into the match only while the host says so. */
    const int open = started && mp_late_open();
    const int door = open != room.open;

    room.open = open;

    if (changed) {
        mp_net_scores_clear();
        mp_late_reset();
    }

    if (changed || door) {
        publish_match();
    }

    if (changed || room.loading) {
        mp_net_loading(started && !dme.heroes_ready);
    }

    mp_net_results_tick();
    mp_net_lobby_refresh_advert();
}

/* The initial SLOTS on servers with an extended JOINED can omit capacity.
 * Pass the host's evidence on to a newcomer before a two-console match loads.
 * Older peers ignore the optional byte and still recognize typed DME. */
static void announce_kinds(int32_t to) {
    const uint8_t controls = 1;

    rac3_mp_net_room_send(to, RELAY_KINDS, &controls, room.host == srv.session && room.controls);
}

/* Complete the Medius transaction only after both this session and its host are assigned.
 * An existing client keeps its stable index, including when a hole is reused. */
static void admit_roster(void) {
    if (!server_clock.known || !pending.count || slots.count != pending.count) {
        return;
    }

    if (slots.capacity) {
        if (slots.capacity > mp_net_max_players() || slots.capacity < slots.count
            || (room.in && room.capacity != slots.capacity)) {
            mp_net_drop(0, PARTY_SLOTS, -1, "room-capacity");

            if (!room.in) {
                mp_net_party_gone();
            }

            return;
        }

        pending.capacity = slots.capacity;
        pending.controls = 1;
    }

    int self = 0, host = 0;

    for (int i = 0; i < pending.count; i++) {
        member* m = &pending.m[i];
        int slot = 0;

        while (slot < pending.capacity && slots.id[slot] != m->id) {
            slot++;
        }

        if (slot >= pending.capacity || (m->index >= 0 && m->index != slot)) {
            return;
        }

        self |= m->id == srv.session;
        host |= m->id == pending.host;
    }

    if (!self || !host) {
        return;
    }

    const int restoring = room.in && mp_resume_snapshot();

    if (restoring) {
        for (int i = 0; i < room.count; ++i) {
            const member* old = room.m + i;

            for (int j = 0; j < pending.count; ++j) {
                if (old->id == pending.m[j].id && slots.id[old->index] != old->id) {
                    return;
                }
            }
        }

        if (pending.epoch < room.epoch
            || (pending.host != room.host && pending.epoch == room.epoch)) {
            return;
        }
    }

    const int first = !room.in;

    struct net_room_state previous = room;
    const int locked = !first && mp_net_match_locked();

    if (!first) {
        pending.former_host = room.former_host;
        pending.controls |= room.controls;
        pending.origin = room.origin;
        pending.started = room.started;
        pending.open = room.open;
        pending.results = room.results;
        pending.played = room.played;
        pending.loading = room.loading;
        pending.integrity = room.integrity;
        pending.advert_due = room.advert_due;
        pending.next_advert = room.next_advert;
    }

    room = pending;
    room.in = 1;

    for (int i = 0; i < room.count; i++) {
        int slot = 0;

        while (slots.id[slot] != room.m[i].id) {
            slot++;
        }

        room.m[i].index = slot;
        int known = 0;

        for (int k = 0; k < previous.count; k++) {
            if (previous.m[k].id == room.m[i].id) {
                known = 1;

                if (restoring) {
                    room.m[i].excluded = previous.m[k].excluded && locked;
                } else {
                    room.m[i] = previous.m[k];
                }
            }
        }

        /* The host let this player into the running match. One missed while this console's own link
         * was broken may have lost its messages, so it stays out. */
        if (locked && !known) {
            room.m[i].late = !restoring;
            room.m[i].excluded = restoring;
        }
    }

    memset(&slots, 0, sizeof slots);
    memset(&pending, 0, sizeof pending);

    if (restoring) {
        /* Their LEFT is among what the broken link lost. */
        for (int k = 0; k < previous.count; k++) {
            if (!mp_net_room_member(previous.m[k].id)) {
                mp_net_dme_retire(previous.m[k].id);
            }
        }

        mp_resume_complete(1);

        if (previous.host != room.host) {
            const int32_t elected = room.host;
            const int32_t epoch = room.epoch;

            room.host = previous.host;
            room.epoch = previous.epoch;
            elect_host(elected, epoch);
        }
    }

    if (first) {
        /* Match the original port's low 31 bits except when a room might
         * straddle the signed wrap. Reserve a day for play and carry the
         * chosen epoch in settings, including after a host change. */
        const int64_t now = mp_net_host_ms() + server_clock.offset;

        room.origin = now & ~INT64_C(0x7fffffff);

        if (now - room.origin > INT32_MAX - 86400000) {
            room.origin += INT64_C(1) << 30;
        }

        server_clock.last = 0;
        mp_net_heartbeat_start();
        rac3_mp_wide_set_slots(room.capacity);
        lobby.own.max_players = room.capacity;
    }

    rac3_room_members_changed();
    mp_net_dme_conn_refresh();
    mp_net_dme_report_members();

    for (int i = 0; i < room.count; i++) {
        int seen = 0;

        for (int j = 0; j < previous.count; j++) {
            seen |= previous.m[j].id == room.m[i].id;
        }

        if (!seen && mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: joined session=%d client=%d host=%d excluded=%d late=%d\n",
                room.m[i].id,
                room.m[i].index,
                room.host,
                room.m[i].excluded,
                room.m[i].late
            );
        }

        if ((!seen || restoring) && !room.m[i].excluded && !room.m[i].away && dme.joined
            && room.m[i].id != srv.session) {
            mp_net_obj_send_all_to(room.m[i].id);
        }
    }
    /* Old ports ignore this kind. Never send them the typed DME envelope. */
    announce_kinds(0);

    if (!first) {
        mp_net_party_successors();

        if (locked && !previous.controls && room.controls) {
            publish_match();
        }

        return;
    }

    rac3_mp_log(
        "[info] rac3: party %s gen=%u session=%d client=%d host=%d capacity=%d\n",
        room.code,
        dme.generation,
        srv.session,
        mp_net_room_index_of(srv.session),
        room.host,
        room.capacity
    );

    /* A party made for the game's create request answers it with this console's own world. */
    if (lobby.create_waiting) {
        /* LOBBY_GAME_CREATE_REQUEST's answer: this console's own world; its settings listed. */
        const lobby_reply* rr = mp_net_lobby_reply_of(1, 0xF4);
        uint8_t reply[0x20];

        if (!mp_match_finish(1)) {
            mp_net_lobby_start(reply, rr, lobby.create_req, M_SUCCESS);
            put32(reply + M_BODY, M_WORLD_OWN);
            mp_net_lobby_push(rr->reply_cls, rr->reply_type, reply, rr->size);
        }

        lobby.create_waiting = 0;
        mp_net_lobby_send_advert();
    }

    /* A party joined for the game's join request answers it. */
    if (lobby.join_waiting) {
        mp_net_lobby_reply_join(M_SUCCESS, get32(lobby.join_req + 0x28));
    }
}

/* Initial SLOTS can arrive before the second low-delay clock sample. */
void mp_net_party_clock_ready(void) {
    if (!room.in && server_clock.known) {
        admit_roster();
    }
}

static int member_label(reader* r, char* name, size_t capacity) {
    if (r->n < 2) {
        return 0;
    }

    const size_t n = r->p[0] * 256u + r->p[1];

    if (n > r->n - 2 || n >= capacity || !mp_label_valid(r->p + 2, n)) {
        return 0;
    }

    mp_net_rd_text(r, name, capacity);

    return 1;
}

/* Stage INFO without answering either request. A reply for the wrong code cannot satisfy
 * the current JOIN, even if its operation happened on this server connection. */
static void on_info(reader* r) {
    char code[8];

    if (!mp_net_field(r, code, sizeof code) || r->n < 5) {
        return;
    }

    const int32_t host = mp_net_rd_i32(r);
    const int count = mp_net_rd_u8(r);
    const int restoring = room.in && mp_resume_snapshot();

    if (room.in && (!restoring || strcmp(code, room.code))) {
        return;
    }

    if (!restoring
        && ((!lobby.create_waiting && !lobby.join_waiting) || !code[0]
            || (lobby.join_waiting && strcmp(lobby.join_code, code))
            || (lobby.create_waiting && host != srv.session))) {
        mp_net_srv_begin(PACKET_PARTY, PARTY_LEAVE);
        mp_net_srv_end();
        return;
    }

    pending = (struct net_room_state){.host = host,
                                      .world = lobby.create_waiting ? M_WORLD_OWN
                                                                    : get32(lobby.join_req + 0x28),
                                      .capacity = lobby.create_waiting ? lobby.own.max_players
                                                                       : lobby.join_capacity};

    if (restoring) {
        memset(&slots, 0, sizeof slots);
        pending.world = room.world;
        pending.capacity = room.capacity;
    }

    snprintf(pending.code, sizeof pending.code, "%s", code);

    for (int i = 0; i < count; i++) {
        char name[33];
        const int32_t id = mp_net_rd_i32(r);

        if (!member_label(r, name, sizeof name) || !room_add(id, name)) {
            pending.count = 0;
            return;
        }
    }

    char description[513];

    if (!mp_net_field(r, description, sizeof description) || (r->n && r->n < 5)) {
        pending.count = 0;
        return;
    }

    if (r->n >= 5) {
        pending.epoch = mp_net_rd_i32(r);
        int away = mp_net_rd_u8(r);

        if (away > count || r->n != (size_t)away * 4) {
            pending.count = 0;
            return;
        }

        while (away--) {
            const int32_t id = mp_net_rd_i32(r);

            for (int k = 0; k < pending.count; k++) {
                if (id == pending.m[k].id) {
                    pending.m[k].away = pending.m[k].excluded = 1;
                }
            }
        }
    }

    if (pending.capacity < 1 || pending.capacity > mp_net_max_players()
        || count > pending.capacity) {
        mp_net_party_gone();
        return;
    }

    admit_roster();
}

/* Reject a short, duplicate or out-of-range snapshot without changing any live mapping. */
static void on_slots(reader* r) {
    const int n = mp_net_rd_u8(r);

    memset(&slots, 0, sizeof slots);
    const int limit = pending.count ? pending.capacity : room.in ? room.capacity : mp_net_width();

    if (n < 1 || n > limit || r->n < (size_t)n * 5 || r->n > (size_t)n * 5 + 1) {
        mp_net_drop(0, PARTY_SLOTS, -1, "slot-count");
        return;
    }

    for (int i = 0; i < n; i++) {
        const int32_t id = mp_net_rd_i32(r);
        const int slot = mp_net_rd_u8(r);

        if (slot >= limit || id <= 0 || slots.id[slot]) {
            mp_net_drop(id, PARTY_SLOTS, -1, "slot-assignment");
            return;
        }

        for (int j = 0; j < ROOM_MAX; j++) {
            if (slots.id[j] == id) {
                mp_net_drop(id, PARTY_SLOTS, -1, "duplicate-session");
                return;
            }
        }

        slots.id[slot] = id;
    }

    slots.capacity = r->n ? mp_net_rd_u8(r) : 0;
    slots.count = n;
    admit_roster();
}

/* Takes the server's PARTY_LIST: the parties of this game become the lobby's game list. */
static void on_list(reader* r, int extended) {
    if (extended && (!srv.filters || !mp_filters_validate(*r))) {
        mp_net_drop(srv.session, PARTY_LIST2, -1, "list-format");
        return;
    }

    if (extended) {
        mp_net_rd_u8(r);
    }

    const int count = mp_net_rd_u8(r);

    /* Retain ids only for worlds still on this server. Never recycle an id
     * for an unrelated party when the UI still has a details page open. */
    static int32_t next_world = M_WORLD_LISTED;
    listed_game listed[32];
    int found = 0;

    /* Each party is read in turn, until the count or the frame runs out. */
    for (int i = 0; i < count && r->n > 0; i++) {
        listed_game g;

        memset(&g, 0, sizeof g);
        char description[64];

        mp_net_rd_text(r, g.code, sizeof g.code);

        if (!member_label(r, g.host, sizeof g.host)) {
            return;
        }

        mp_text_label(g.host, sizeof g.host, g.host);
        g.players = mp_net_rd_u8(r);
        g.max = mp_net_rd_u8(r);
        mp_net_rd_text(r, description, sizeof description);
        const size_t n = (size_t)mp_net_rd_u16(r);
        const int ok = mp_net_advert_read(&g.ad, r, n);

        if (g.ad.max_players > 0 && g.max > g.ad.max_players) {
            g.max = g.ad.max_players;
        }

        if (extended) {
            const size_t bytes = mp_custom_listing(&g.policy, r->p, r->n, srv.admin);

            r->p += bytes;
            r->n -= bytes;

            if (g.players + g.policy.reserved >= g.max) {
                g.policy.flags |= MP_FULL;
            }

            if (!mp_filters_show(&g.policy, g.max)) {
                continue;
            }
        }

        g.policy.map = 39 + (((uint32_t)g.ad.field3 >> 3) & 31);
        g.policy.mode = ((uint32_t)g.ad.field3 >> 11) & 3;

        /* A party of this game whose host has not described its game yet is not shown. */
        if (!ok || found == 32 || g.players < 1 || g.players > g.max
            || !mp_advert_valid(
                g.ad.min_players,
                g.ad.max_players,
                g.ad.level,
                g.ad.rules,
                (uint32_t)g.ad.field3,
                g.ad.status,
                g.max
            )
            || (!extended
                && (g.ad.status >= 2 || g.ad.max_players < 1
                    || g.ad.max_players > mp_net_max_players()))) {
            continue;
        }

        g.ad.max_players = g.max;

        for (int j = 0; j < lobby.games_count; j++) {
            if (!strcmp(g.code, lobby.games[j].code)) {
                g.world = lobby.games[j].world;
                break;
            }
        }

        if (!g.world) {
            g.world = next_world;
            next_world = next_world == INT32_MAX ? M_WORLD_LISTED : next_world + 1;
        }

        listed[found++] = g;
    }

    memcpy(lobby.games, listed, (size_t)found * sizeof listed[0]);

    if (mp_net_log() && (count > 0 || lobby.games_count > 0)) {
        rac3_mp_log("[info] rac3: online: %d games listed, %d kept\n", count, found);
    }

    lobby.games_count = found;
    mp_match_listed();

    /* A game list request waiting for the server is answered now. */
    if (lobby.list_waiting) {
        mp_net_lobby_reply_list();
    }
}

/* Forget pending as well as live membership. LEFT may follow HOST_CHANGED or
 * overtake an incomplete JOINED/SLOTS pair. Keep the remaining join order. */
static void remove_member(struct net_room_state* list, int32_t id) {
    for (int i = 0; i < list->count; i++) {
        if (list->m[i].id == id) {
            list->count--;
            memmove(&list->m[i], &list->m[i + 1], (size_t)(list->count - i) * sizeof(member));
            return;
        }
    }
}

static void remove_session(int32_t id) {
    const int was_pending = pending.count;

    remove_member(&pending, id);
    const member* m = mp_net_room_member(id);

    if (m || pending.count != was_pending) {
        /* A sender may leave between JOINED and SLOTS. Its queued frames
         * cannot acquire a slot in this generation. */
        mp_net_dme_retire(id);
    }

    if (!m) {
        return;
    }

    const int index = m->index;

    remove_member(&room, id);
    rac3_room_members_changed();
    mp_net_dme_report_members();

    if (id == room.former_host) {
        room.former_host = 0;
        rac3_room_host_changed(mp_net_match_locked());
    }

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: left session=%d client=%d host=%d\n", id, index, room.host);
    }

    mp_net_party_successors();
}

/* func_00197460 raises a "host gone" dialog flag. A completed server election
 * has already resolved that condition. Never move a hero to fill slot zero in play. */
static void change_host(reader* r) {
    const int32_t id = mp_net_rd_i32(r);
    const int32_t epoch = r->n >= 4 ? mp_net_rd_i32(r) : room.epoch + 1;

    elect_host(id, epoch);
}

/* Apply a live election and a missed election through the same guest callbacks. */
static void elect_host(int32_t id, int32_t epoch) {
    /* Election can overtake the initial clock samples or the DME join callback.
     * Decline before touching the guest. A decline keeps the client in the party. */
    if (!room.in && pending.count && epoch > pending.epoch) {
        pending.host = id == srv.session ? 0 : id;
        pending.epoch = epoch;
    }

    const member* next = mp_net_room_member(id);

    if (id == srv.session && epoch > room.epoch && id != room.host
        && (!next || next->excluded || next->away || mp_late_waiting() || !dme.joined
            || !dme.cb_host || !GREF(gaddr, RAC3_MADDR(0x00241640u)))) {
        if (srv.stream) {
            mp_net_srv_begin(PACKET_PARTY, PARTY_HOST_CHANGED);
            mp_net_srv_u8(1);
            mp_net_srv_u8(0);
            mp_net_srv_end();
        }

        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: decline session=%d client=%d epoch=%d\n",
                id,
                next ? next->index : -1,
                epoch
            );
        }

        return;
    }

    if (!room.in && pending.count) {
        return;
    }

    if (!next || next->excluded || next->away || epoch <= room.epoch || id == room.host) {
        mp_net_drop(id, PARTY_HOST_CHANGED, -1, "invalid-host");
        return;
    }

    const int32_t old = room.host;
    const int before = mp_net_room_index_of(old);
    const int after = next->index;
    const int locked = mp_net_match_locked();

    mp_net_scores_clear();
    room.host = id;
    room.epoch = epoch;
    pending.host = id;
    pending.epoch = epoch;
    mp_net_dme_conn_refresh();
    /* LEFT follows a departure, but never a decline. An away client's slot is
     * reserved too. Transfer GameSettings before LEFT can retire its creator. */
    room.former_host = old;

    if (dme.joined) {
        mp_net_dme_callback(dme.cb_host, before, after, 0);
        GREF(uint8_t, NET_BLOCK + 0x169) = 0;
        /* func_L39_006D4030 sets the separate Medius host bit on CREATE. */
#ifdef RAC3_PAL
        GFN(int (*)(int), 0x0019B798u)(id == srv.session);
#else
        GFN(int (*)(int), 0x0019B8D8u)(id == srv.session);
#endif
        lobby.own_valid = id == srv.session;
        rac3_room_host_changed(locked);
        mp_net_obj_host(old);

        /* The original state-17 notification is one-shot. Repeat it to the
         * elected host if this map had already completed its attachment pass. */
        if (locked && dme.heroes_ready && room.host != srv.session) {
            for (int local = 0; local < mp_net_local_players(); local++) {
                rac3_mp_net_slot_update(local, 0, 0, 8, 0, 0);
            }
        }
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: host session=%d client=%d previous=%d epoch=%d\n", id, after, old, epoch
        );
    }

    mp_net_party_successors();
    publish_match();
}

/* Takes a PACKET_PARTY frame and applies its opcode to the room. */
void mp_net_on_party(reader* r) {
    const int op = mp_net_rd_u8(r);

    /* Each party opcode changes the room in its own way. */
    switch (op) {
        case PARTY_INFO:
            on_info(r);
            break;
        case PARTY_JOINED: {
            char name[33];
            const int32_t id = mp_net_rd_i32(r);

            if (!member_label(r, name, sizeof name) || r->n > 1) {
                mp_net_drop(id, PARTY_JOINED, -1, "join-name");
                break;
            }

            if (room.in && !pending.count) {
                pending = room;
            }

            const int slot = r->n ? mp_net_rd_u8(r) : -1;

            if (!pending.count || !name[0] || slot >= pending.capacity
                || pending.count >= pending.capacity || !room_add(id, name)) {
                mp_net_drop(id, PARTY_JOINED, -1, "join-assignment");

                if (room.in && pending.count == room.count) {
                    memset(&pending, 0, sizeof pending);
                }

                break;
            }

            if (slot >= 0) {
                pending.controls = 1;
                pending.m[pending.count - 1].index = slot;
            }

            admit_roster();
            break;
        }
        case PARTY_LEFT:
            remove_session(mp_net_rd_i32(r));
            break;
        case PARTY_END:
        case PARTY_KICKED:
            rac3_mp_log("[info] rac3: online: the party is gone\n");
            mp_net_party_gone();

            /* The server removed this console (a host's PARTY_KICK, or the game data check):
             * told in the game's words, as its staging room tells a kick (func_L39_006C1730 ->
             * func_L39_006C3778 with text 0x1600). A match running shows the game's network-error
             * box in its HUD meanwhile (keep_players_begin, mp_dme.c). */
            if (op == PARTY_KICKED) {
                rac3_mp_ui_game_notice(TEXT_KICKED);
            }

            break;
        case PARTY_HOST_CHANGED:
            change_host(r);
            break;
        case PARTY_RESUME: {
            const int32_t id = mp_net_rd_i32(r);
            const int back = mp_net_rd_u8(r);
            member* m = mp_net_room_member(id);

            if (m && id != srv.session) {
                /* A held slot stays in the guest roster. Ignore its packets until it returns. */
                m->away = !back;

                if (!srv.rooms || (back && !mp_net_match_locked())) {
                    m->excluded = !back || mp_net_match_locked();
                }

                m->kinds = 0;
                mp_net_dme_report_members();

                if (back && !m->excluded) {
                    announce_kinds(id);
                    mp_net_obj_send_all_to(id);
                }

                rac3_room_members_changed();
                mp_net_party_successors();

                if (mp_net_log()) {
                    rac3_mp_log(
                        "[info] rac3: resume session=%d client=%d back=%d excluded=%d\n",
                        id,
                        m->index,
                        back,
                        m->excluded
                    );
                }
            }

            break;
        }
        case PARTY_SLOTS:
            on_slots(r);
            break;
        case PARTY_LIST:
        case PARTY_LIST2:
            on_list(r, op == PARTY_LIST2);
            break;
        case PARTY_CHANNEL2:
        case PARTY_RESERVED:
        case PARTY_RECEIPT:
        case PARTY_EVIDENCE:
        case PARTY_ROLES:
            mp_filters_packet(op, *r);
            break;
        default:
            break;
    }
}
