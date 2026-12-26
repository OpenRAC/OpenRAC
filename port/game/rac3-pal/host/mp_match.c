/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * In-game invitations and Quick Match. The game thread owns these snapshots.
 */
#include "mp_match.h"

#include "mp_bot.h"
#include "mp_custom_map.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_text.h"
#include "openrac/game_host.h"

static struct {
    mp_invitation inbox[16];
    int64_t until[16], started;
    mp_peer peers[64];
    int count, more, notes, status, mode, asked, granting, finds;
    int32_t cursor;
    int fallback;
    listed_game game;
    mp_match_progress progress;
} match;

static int online_match(void) {
    return srv.stream && srv.login == LOGIN_READY && !srv.locked && !mp_resume_active();
}

static int seeking(void) {
    const int step = match.progress.step;

    return step == MP_MATCH_SEARCH || step == MP_MATCH_JOIN || step == MP_MATCH_CREATE;
}

static int match_available(void) {
    return online_match() && !room.in && !lobby.join_waiting && !lobby.create_waiting && !seeking();
}

int mp_peers_ask(int32_t after) {
    if (!online_match() || !srv.invites || after < 0) {
        return 0;
    }

    match.cursor = after;
    mp_net_srv_begin(PACKET_INVITE, 4);
    mp_net_srv_i32(after);
    mp_net_srv_u8(mp_net_local_players());
    mp_net_srv_end();

    return 1;
}

const mp_peer* mp_peers(int* count, int* more) {
    *count = match.count;
    *more = match.more;
    return match.peers;
}

int mp_invite(int32_t session) {
    if (!online_match() || !room.in || !srv.invites || session <= 0 || session == srv.session
        || mp_net_room_member(session) || mp_contacts_blocked(session, 0)) {
        return 0;
    }

    match.status = 0;
    mp_net_srv_begin(PACKET_INVITE, 0);
    mp_net_srv_i32(session);
    mp_net_srv_end();

    return 1;
}

int mp_invite_status(void) {
    return match.status;
}

static void remove_note(uint64_t id) {
    const int64_t now = mp_net_host_ms();
    int n = 0;

    for (int i = 0; i < match.notes; ++i) {
        mp_invitation note = match.inbox[i];

        if (note.id != id && now < match.until[i]
            && !mp_contacts_blocked(note.from.session, note.from.account)) {
            note.seconds_left = (int)((match.until[i] - now + 999) / 1000);
            match.inbox[n] = note;
            match.until[n++] = match.until[i];
        }
    }

    match.notes = n;
}

const mp_invitation* mp_inbox(int* count) {
    remove_note(0);
    *count = match.notes;
    return match.inbox;
}

static void begin_join(int grant) {
    match.progress.step = MP_MATCH_JOIN;
    match.granting = grant;
    lobby.join_waiting = 1;
    lobby.join_ms = mp_net_host_ms();
    lobby.join_code[0] = 0;
    memset(lobby.join_req, 0, sizeof lobby.join_req);
}

int mp_match_follow_ticket(void) {
    /* The server answers with the player's room, as it does an accepted invitation. */
    if (!match_available() || !srv.invites) {
        return 0;
    }

    match.progress = (mp_match_progress){0};
    begin_join(1);
    mp_net_srv_begin(PACKET_INVITE, 6);
    mp_net_srv_end();

    return 1;
}

/* Reads the server's words about bots: the most this player may bring, or a ticket for one.
 * Returns 0 for a packet that is neither. */
static int bot_word(int op, reader r) {
    if (op == 5 && r.n == 1) {
        mp_bots_limit(*r.p);
        return 1;
    }

    /* A ticket is a short text; one too long is cut and then no ticket. */
    if (op == 6 && r.n >= 2) {
        char ticket[64];

        mp_net_rd_text(&r, ticket, sizeof ticket);
        mp_bots_ticket(ticket);
        return 1;
    }

    return 0;
}

int mp_invite_answer(uint64_t id, int accept) {
    if (!online_match() || !srv.invites || !id || (accept && !match_available())) {
        return 0;
    }

    remove_note(0);

    for (int i = 0; i < match.notes; ++i) {
        if (match.inbox[i].id != id) {
            continue;
        }

        remove_note(id);

        if (accept) {
            match.progress = (mp_match_progress){0};
            begin_join(1);
        }

        mp_net_srv_begin(PACKET_INVITE, accept ? 1 : 2);
        mp_net_srv_i32((int32_t)(id >> 32));
        mp_net_srv_i32((int32_t)id);

        if (accept) {
            mp_net_srv_u8(mp_net_ask_players());
        }

        mp_net_srv_end();
        return 1;
    }

    return 0;
}

int mp_friend_join(int32_t session) {
    if (!match_available() || !srv.invites) {
        return 0;
    }

    for (int i = 0; i < match.count; ++i) {
        const mp_peer* peer = &match.peers[i];

        if (peer->session == session && peer->game[0] && mp_room_friend(peer->account)
            && !mp_contacts_blocked(session, peer->account)) {
            match.progress = (mp_match_progress){0};
            begin_join(1);
            mp_net_srv_begin(PACKET_INVITE, 3);
            mp_net_srv_i32(session);
            mp_net_srv_u8(mp_net_ask_players());
            mp_net_srv_end();
            return 1;
        }
    }

    return 0;
}

/* The call site checks for eight bytes before consuming an opaque id. */
static uint64_t invite_long(reader* r) {
    const uint64_t high = (uint32_t)mp_net_rd_i32(r);

    return high << 32 | (uint32_t)mp_net_rd_i32(r);
}

static int read_peer(reader* r, mp_peer* peer) {
    char name[129];

    peer->session = mp_net_rd_i32(r);

    if (peer->session <= 0 || !mp_net_field(r, name, sizeof name) || !name[0] || r->n < 8) {
        return 0;
    }

    mp_chat_name(peer->name, sizeof peer->name, name);
    peer->account = invite_long(r);
    peer->friend_here = mp_room_friend(peer->account);

    return 1;
}

static int invite_page(reader r) {
    if (r.n < 2) {
        return 0;
    }

    const int more = mp_net_rd_u8(&r);
    const int n = mp_net_rd_u8(&r);

    if (more > 1 || n > 64 || (more && n != 64)) {
        return 0;
    }

    mp_peer page[64] = {0};
    int32_t after = match.cursor;

    for (int i = 0; i < n; ++i) {
        mp_peer* peer = page + i;

        if (!read_peer(&r, peer) || peer->session <= after
            || !mp_net_field(&r, peer->key, sizeof peer->key)
            || !mp_net_field(&r, peer->game, sizeof peer->game)
            || (peer->key[0]
                && (strlen(peer->key) != 64 || strspn(peer->key, "0123456789abcdef") != 64))
            || (peer->game[0]
                && (strlen(peer->game) != 6
                    || strspn(peer->game, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 6))) {
            return 0;
        }

        after = peer->session;
    }

    if (r.n) {
        return 0;
    }

    memcpy(match.peers, page, sizeof page);
    match.count = n;
    match.more = more;

    for (int i = 0; i < n; ++i) {
        mp_server_seen(page[i].account);
    }

    return 1;
}

static int add_note(reader r) {
    static const char* const maps[] =
        {"Bakisi Isles",
         "Hoven Gorge",
         "Outpost X12",
         "Korgon Outpost",
         "Metropolis",
         "Blackwater City",
         "Command Center",
         "Blackwater Docks",
         "Aquatos Sewers",
         "Marcadia Palace"};
    static const char* const modes[] = {"Siege", "CTF", "Deathmatch", "Custom"};

    if (r.n < 9) {
        return 0;
    }

    mp_invitation note = {0};

    note.id = invite_long(&r);
    note.seconds_left = mp_net_rd_u8(&r);

    if (!note.id || !note.seconds_left || note.seconds_left > 60 || !read_peer(&r, &note.from)
        || r.n < 4 || mp_contacts_blocked(note.from.session, note.from.account)) {
        return 0;
    }

    note.players = mp_net_rd_u8(&r);
    note.capacity = mp_net_rd_u8(&r);
    const size_t n = (size_t)mp_net_rd_u16(&r);

    if (!note.players || note.players > note.capacity || note.capacity > ROOM_MAX || n != r.n
        || n > 512) {
        return 0;
    }

    game_advert ad;

    if (n && !mp_net_advert_read(&ad, &r, n)) {
        return 0;
    }

    const int map = n ? (ad.field3 >> 3) & 15 : 0;

    snprintf(note.map, sizeof note.map, "%s", map ? maps[(map - 1) % 10] : "Choosing map");
    snprintf(note.mode, sizeof note.mode, "%s", n ? modes[(ad.field3 >> 11) & 3] : "Choosing mode");
    snprintf(note.seats, sizeof note.seats, "%d/%d", note.players, note.capacity);
    remove_note(0);

    if (match.notes == 16) {
        return 0;
    }

    for (int i = 0; i < match.notes; ++i) {
        if (match.inbox[i].id == note.id) {
            return 0;
        }
    }

    match.until[match.notes] = mp_net_host_ms() + note.seconds_left * 1000;
    match.inbox[match.notes++] = note;

    return 1;
}

/* Keep private worlds out of the public list, including after a refresh. */
static void select_match(const listed_game* game) {
    match.game = *game;
    snprintf(lobby.join_code, sizeof lobby.join_code, "%s", game->code);
    lobby.join_capacity = game->max;
    lobby.join_revision = game->policy.revision;
    lobby.own = game->ad;
    put32(lobby.join_req + 0x28, game->world);
}

const listed_game* mp_match_game(int32_t world) {
    return room.in && room.world == world && match.progress.step == MP_MATCH_READY
                   && match.game.world == world
               ? &match.game
               : NULL;
}

static int invite_grant(reader r) {
    uint8_t frame[1024] = {MP_POLICY_VERSION, 1};

    if (!match.granting || !lobby.join_waiting || r.n > sizeof frame - 2) {
        return 0;
    }

    memcpy(frame + 2, r.p, r.n);

    if (!mp_filters_validate((reader){frame, r.n + 2})) {
        return 0;
    }

    listed_game g = {.world = M_WORLD_LISTED - 1};
    char description[129];

    mp_net_rd_text(&r, g.code, sizeof g.code);
    mp_net_rd_text(&r, g.host, sizeof g.host);
    mp_text_label(g.host, sizeof g.host, g.host);
    g.players = mp_net_rd_u8(&r);
    g.max = mp_net_rd_u8(&r);
    mp_net_rd_text(&r, description, sizeof description);
    const size_t n = (size_t)mp_net_rd_u16(&r);

    if (g.max > mp_net_max_players() || (n && !mp_net_advert_read(&g.ad, &r, n))
        || !mp_custom_listing(&g.policy, r.p, r.n, srv.admin)) {
        return 0;
    }

    g.ad.max_players = g.max;
    select_match(&g);
    match.granting = 0;

    return 1;
}

void mp_match_packet(reader r) {
    if (!srv.invites || !r.n || srv.login != LOGIN_READY) {
        return;
    }

    const int op = mp_net_rd_u8(&r);

    if (op == 1 && r.n == 8) {
        remove_note(invite_long(&r));
    } else if (op == 2 && r.n == 1 && *r.p <= 1) {
        match.status = *r.p ? -1 : 1;
    } else if (!((op == 0 && add_note(r)) || (op == 3 && invite_page(r))
                 || (op == 4 && invite_grant(r)) || bot_word(op, r))) {
        if (op == 4 && match.granting) {
            mp_net_lobby_reply_join(M_GAME_NOT_FOUND, 0);
        }

        mp_net_drop(srv.session, PACKET_INVITE, -1, "invite");
    }
}

mp_match_progress mp_match_state(void) {
    return match.progress;
}

int mp_match_creating(void) {
    return match.progress.step == MP_MATCH_CREATE;
}

int mp_match_finish(int success) {
    if (match.progress.step != MP_MATCH_JOIN && match.progress.step != MP_MATCH_CREATE) {
        return 0;
    }

    match.progress.step = success ? MP_MATCH_READY : MP_MATCH_FAILED;
    match.progress.world = success ? room.world : 0;
    match.granting = 0;

    return 1;
}

void mp_match_cancel(void) {
    if (!seeking()) {
        return;
    }

    if (match.progress.step != MP_MATCH_SEARCH) {
        lobby.join_waiting = lobby.create_waiting = lobby.own_valid = lobby.create_echo = 0;
        mp_net_party_cancel_match();
    }

    match.progress.step = MP_MATCH_CANCELLED;
    match.granting = 0;
}

void mp_match_close(void) {
    memset(&match, 0, sizeof match);
}

/* Cost in milliseconds. Prefer a friend by 120 ms and each spare seat by 4 ms. */
static int best_match(int locals) {
    int best = -1, cost = INT32_MAX;

    match.progress.checked = lobby.games_count;
    match.progress.eligible = 0;

    for (int i = 0; i < lobby.games_count; ++i) {
        const listed_game* game = lobby.games + i;
        const mp_listing* p = &game->policy;
        const int seats = game->max - game->players - p->reserved;
        const int mode = (game->ad.field3 >> 11) & 3;

        if (mode > 2 || (match.mode >= 0 && match.mode != mode) || game->max > mp_net_max_players()
            || seats < locals || locals > mp_net_map_seats(mp_net_advert_map(&game->ad))
            || (game->ad.status >= 2 && !(p->flags & MP_OPEN_MATCH)) || p->custom != 0
            || (p->revision && !mp_filters_open(p, game->max))) {
            continue;
        }

        ++match.progress.eligible;
        int friends = 0;

        for (int j = 0; j < game->ad.roster.count; ++j) {
            const int32_t account = game->ad.roster.account[j];

            friends |= account > 0 && mp_room_friend((uint64_t)account);
        }

        for (int j = 0; j < match.count; ++j) {
            friends |= match.peers[j].friend_here && !strcmp(match.peers[j].game, game->code);
        }

        const int ping = p->revision && p->latency_ms >= 0 ? p->latency_ms : 500;
        const int suitable = srv.quick_match && (p->flags & MP_SUITS);

        /* A room that waits comes before a match that runs. */
        const int running = p->phase ? 1 << 20 : 0;

        const int score = ping - 4 * seats - (friends ? 120 : 0) - (suitable ? 65536 : 0) + running;

        if (score < cost
            || (score == cost && best >= 0 && strcmp(game->code, lobby.games[best].code) < 0)) {
            best = i;
            cost = score;
        }
    }

    return best;
}

/* The last eligible choice stays available if a refresh times out. */
static void join_best(void) {
    begin_join(0);
    select_match(&match.game);
    mp_net_admission(PARTY_JOIN, lobby.join_code);
}

void mp_match_listed(void) {
    if (match.progress.step != MP_MATCH_SEARCH || !match.asked) {
        return;
    }

    const int best = best_match(mp_net_local_players());

    match.fallback = best >= 0;

    /* Refresh within the ordinary search window before taking another game. */
    if (best >= 0) {
        match.game = lobby.games[best];

        if (srv.quick_match && !(match.game.policy.flags & MP_SUITS)
            && mp_net_host_ms() - match.started < PARTY_GIVE_UP_MS) {
            match.asked = 0;
            return;
        }

        join_best();
        return;
    }

    if (match.finds) {
        match.progress.step = MP_MATCH_NONE;
        return;
    }

    match.progress.step = MP_MATCH_CREATE;
    mp_custom_choose(0);
    memset(lobby.create_req, 0, sizeof lobby.create_req);
    const int max = mp_net_max_players();

    lobby.own = (game_advert){.min_players = 2,
                              .max_players = max < 8 ? max : 8,
                              .level = 40,
                              .field3 = 8 | ((match.mode < 0 ? 0 : match.mode) << 11),
                              .name = "Quick Match"};
    lobby.create_echo = 0;
    lobby.own_valid = lobby.create_waiting = 1;
    lobby.create_ms = mp_net_host_ms();
    mp_net_admission(PARTY_CREATE, lobby.own.name);
}

int mp_quick_start(int mode) {
    if (!match_available() || mode < -1 || mode > 2) {
        return 0;
    }

    match.progress = (mp_match_progress){.step = MP_MATCH_SEARCH};
    match.mode = mode;
    match.started = mp_net_host_ms();
    match.asked = lobby.list_waiting;
    match.fallback = 0;
    match.finds = 0;

    return 1;
}

int mp_quick_find(int mode) {
    if (!mp_quick_start(mode)) {
        return 0;
    }

    match.finds = 1;

    return 1;
}

void mp_match_tick(void) {
    mp_bots_frame();

    if (match.progress.step == MP_MATCH_READY && !room.in) {
        match.progress = (mp_match_progress){0};
    }

    if (match.progress.step != MP_MATCH_SEARCH) {
        return;
    }

    const int64_t now = mp_net_host_ms();

    /* Do not let a delayed refresh consume the fallback. */
    if (online_match() && match.fallback && now - match.started >= PARTY_GIVE_UP_MS) {
        join_best();
    } else if (!online_match() || now - match.started > PARTY_GIVE_UP_MS + LIST_MIN_MS) {
        match.progress.step = MP_MATCH_FAILED;
    } else if (!match.asked && (!lobby.listed_ms || now - lobby.listed_ms >= LIST_MIN_MS)) {
        match.asked = 1;
        lobby.listed_ms = now;
        mp_peers_ask(0);
        mp_net_request_list();
    }
}
