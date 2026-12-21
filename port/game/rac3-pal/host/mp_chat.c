/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The server stamps CHAT2 with a session, never a name. ROSTER is independent
 * of the DME callback queue so a slow map load cannot lose the chat audience.
 * Only the game thread pumps these frames and the window's input. */
#include "mp_hud_panel.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "openrac/game_host.h"

#ifndef OPENRAC_CARD_TARGET
#define OPENRAC_CARD_TARGET "Other"
#endif
#ifndef OPENRAC_CARD_OFFICIAL
#define OPENRAC_CARD_OFFICIAL 0
#endif

enum {
    CHAT_LOBBY,
    CHAT_PARTY,
    CHAT_TEAM
};

typedef struct openrac_chat_member chat_member;
typedef struct openrac_player_card chat_card;
typedef struct openrac_chat_line chat_line;

static struct chat_roster {
    int32_t host;
    int count;
    chat_member members[32];
    int32_t last_message[32];
    struct openrac_online_seat seats[24];
} roster;

/* Sessions whose arrival is already in the history. A player who comes into
 * the city and then into our party is the same arrival: announce it once.
 * A departure forgets the session, so a later return is announced again. */
static struct {
    int32_t session[64];
    unsigned next;
} announced;

static int announce(int32_t session, int arrived) {
    for (int i = 0; i < 64; i++) {
        if (announced.session[i] == session) {
            if (!arrived) {
                announced.session[i] = 0;
            }
            return !arrived;
        }
    }
    if (arrived) {
        announced.session[announced.next++ % 64] = session;
    }
    return arrived;
}

static struct {
    int64_t card_at, credit_at, credit;
    int input, visible;
    unsigned next, cursor;

    struct {
        char text[129];
        int64_t time;
        int quick;
    } sent[10];
} sending;

/* An account survives a reconnect. Guests are scoped to this connection. */
static struct {
    uint64_t account;
    int32_t session;
    int text;
    unsigned pings;
} muted[64];

static void chat_log(const char* event, int32_t session, int value) {
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: chat %s session=%d value=%d\n", event, session, value);
    }
}

static chat_member* chat_lookup(chat_member* members, int count, int32_t id) {
    for (int i = 0; i < count; i++) {
        if (members[i].session == id) {
            return members + i;
        }
    }
    return NULL;
}

static chat_member* sender_of(int32_t id) {
    return chat_lookup(roster.members, roster.count, id);
}

static int filtering(void) {
    return openrac_game_option("game_chat_filter", 1);
}

void mp_chat_name(char* dest, size_t size, const char* name) {
    char clean[129];
    if (!mp_text_clean(clean, (const uint8_t*)name, strlen(name), filtering())) {
        strcpy(clean, "?");
    }
    mp_text_game(dest, size, clean);
}

static int32_t game_id(int32_t id) {
    const member m = {.id = id};
    return mp_net_member_game_id(&m);
}

int mp_chat_population(void) {
    return roster.count ? roster.count : 1;
}

void mp_chat_channel_player(int index, char name[32], int32_t* id) {
    if (index >= 0 && index < roster.count) {
        const chat_member* player = roster.members + index;
        mp_text_game(name, 32, player->name);
        *id = player->game_id;
        return;
    }
    mp_chat_name(name, 32, lobby.name);
    *id = mp_net_login_id();
}

/* The Medius fields have 64 bytes including the terminator. The keyboard
 * func_L39_006BBD80 explicitly limits public text to 0x3E characters. */
int mp_chat_check(const uint8_t* field, char text[129]) {
    const uint8_t* end = memchr(field, 0, 64);
    if (!end) {
        return 0;
    }
    const size_t n = (size_t)(end - field);
    const int count = mp_text_clean(text, field, n, 0);
    return count && count <= 62 && strlen(text) == n && !memcmp(text, field, n);
}

static int available(int64_t now, const char* text, int quick) {
    const int64_t credit = sending.credit + now - sending.credit_at;
    sending.credit_at = now;
    sending.credit = credit > 4500 ? 4500 : credit;
    for (int i = 0; i < 10; i++) {
        if (sending.sent[i].text[0] && now - sending.sent[i].time < 10000
            && sending.sent[i].quick == quick && !strcmp(text, sending.sent[i].text)) {
            chat_log("drop=duplicate", srv.session, quick);
            return 0;
        }
    }
    if (sending.credit < 1500) {
        chat_log("drop=rate", srv.session, quick);
        return 0;
    }
    return 1;
}

/* func_L39_006BBD80 echoes if func_L39_006DA090 succeeds. Preview the
 * limit on the city keyboard's 1/0x98, then debit only on the actual 1/0x3B.
 * Other screens use the same text check for player and game names. */
int mp_chat_check_send(const char* text) {
    if (!rac3_mp_ui_public_chat()) {
        return 1;
    }
    return srv.chat && sender_of(srv.session) && !roster.host
           && available(mp_net_host_ms(), text, -1);
}

static int spend(int64_t now, const char* text, int quick) {
    if (!available(now, text, quick)) {
        return 0;
    }
    sending.credit -= 1500;
    const unsigned i = sending.cursor++ % 10;
    sending.sent[i].time = now;
    sending.sent[i].quick = quick;
    snprintf(sending.sent[i].text, sizeof sending.sent[i].text, "%s", text);
    return 1;
}

static int chat_send(int team, int quick, const char* text) {
    const int channel = team ? CHAT_TEAM : room.in ? CHAT_PARTY : CHAT_LOBBY;
    char clean[129];
    if (!openrac_online.active || !srv.stream || srv.login != LOGIN_READY
        || !openrac_game_option("game_chat", 1) || quick < -1 || quick > 7
        || (!srv.chat && (channel != CHAT_PARTY || quick >= 0))
        || (srv.chat && (!sender_of(srv.session) || !!roster.host != !!room.in))
        || (team && (!room.in || sender_of(srv.session)->team < 0))) {
        chat_log("drop=audience", srv.session, channel);
        return 0;
    }
    if (quick >= 0) {
        text = mp_text_quick(1, quick);
    } else {
        if (openrac_game_option("game_quick_only", 0) || !text
            || !mp_text_clean(clean, (const uint8_t*)text, strlen(text), 0)) {
            chat_log("drop=text", srv.session, channel);
            return 0;
        }
        text = clean;
    }
    if (!spend(mp_net_host_ms(), text, quick)) {
        return 0;
    }
    if (srv.chat) {
        if (!++sending.next) {
            sending.next++;
        }
        mp_net_srv_begin(PACKET_CHAT2, channel);
        mp_net_srv_u8(quick >= 0);
        mp_net_srv_i32((int32_t)sending.next);
        if (quick >= 0) {
            mp_net_srv_u8(quick);
        } else {
            mp_net_srv_bytes(text, strlen(text));
        }
    } else {
        mp_net_srv_begin(PACKET_CHAT, -1);
        mp_net_srv_text(text);
    }
    mp_net_srv_end();
    chat_log("send", srv.session, channel);
    return 1;
}

/* func_0017EC38 also carries hidden control whispers. Never rebroadcast
 * them, or a private message, to the public room. */
void mp_chat_request(const uint8_t* req, size_t size) {
    char text[129];
    if (size != 0x70 || get32(req + 0x28) || get32(req + 0x2c) != -1
        || !mp_chat_check(req + 0x30, text)) {
        chat_log("drop=medius", srv.session, (int)size);
        return;
    }
    if (!chat_send(0, -1, text)) {
        rac3_mp_ui_game_notice(0x184F); /* Message Send Failed */
    }
}

static void history(chat_line line) {
    if (openrac_online.lines == 64) {
        memmove(openrac_online.history, openrac_online.history + 1, 63 * sizeof line);
        openrac_online.lines--;
    }
    line.time = mp_net_host_ms();
    openrac_online.history[openrac_online.lines++] = line;
}

static void system_line(const chat_member* player, const char* action) {
    if (player && openrac_game_option("game_chat", 1)) {
        chat_line line = {.team = -1, .quick = -1};
        size_t end = sizeof line.text - strlen(action) - 2;
        while (end && ((unsigned char)player->name[end] & 0xc0) == 0x80) {
            end--;
        }
        snprintf(line.text, sizeof line.text, "%.*s %s", (int)end, player->name, action);
        history(line);
    }
}

static int mute_index(const chat_member* player) {
    for (int i = 0; i < 64; i++) {
        if (player->account ? muted[i].account == player->account
                            : !muted[i].account && muted[i].session == player->session) {
            return i;
        }
    }
    return -1;
}

static void read_mutes(chat_member* player) {
    const int i = mute_index(player);
    player->muted = i >= 0 && muted[i].text;
    player->ping_muted = i >= 0 ? muted[i].pings : 0;
}

/* Text belongs to a session. A split pair can be muted separately for pings. */
static void change_mute(int32_t id, int local) {
    chat_member* player = sender_of(id);
    if (!player || id == srv.session) {
        return;
    }
    int at = mute_index(player);
    if (at < 0) {
        for (int i = 0; i < 64; i++) {
            if (!muted[i].session) {
                at = i;
                muted[i].session = id;
                muted[i].account = player->account;
                break;
            }
        }
    }
    if (at < 0) {
        return;
    }
    if (local < 0) {
        muted[at].text ^= 1;
    } else {
        muted[at].pings ^= 1u << local;
        mp_ping_forget(id, local);
    }
    if (!muted[at].text && !muted[at].pings) {
        memset(&muted[at], 0, sizeof muted[at]);
    }
    read_mutes(player);
    chat_member* visible = openrac_online.members + (player - roster.members);
    visible->muted = player->muted;
    visible->ping_muted = player->ping_muted;
    if (local < 0) {
        chat_log("mute", id, player->muted);
        system_line(player, player->muted ? "muted" : "unmuted");
    } else {
        chat_log("ping-mute", id, (int)player->ping_muted);
    }
}

static void toggle_mute(int32_t id) {
    change_mute(id, -1);
}

static void toggle_ping(int32_t id, int local) {
    if (local >= 0 && local < 2) {
        change_mute(id, local);
    }
}

/* A string read into a bounded destination without truncating overlong or partial frames. */
static int field(reader* r, char* out, size_t capacity) {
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

static int ascii_field(reader* r, char* out, size_t capacity, int required) {
    if (!field(r, out, capacity)) {
        return 0;
    }
    int visible = 0;
    for (; *out; out++) {
        if (*out < 32 || *out > 126) {
            return 0;
        }
        visible |= *out != ' ';
    }
    return visible || !required;
}

static int read_card(reader* r, chat_card* card) {
    if (!r->n) {
        return 0;
    }
    *card = (chat_card){.visibility = mp_net_rd_u8(r)};
    if (card->visibility < 2) {
        return 1;
    }
    if (card->visibility != 2 || !r->n || (card->platform = mp_net_rd_u8(r)) > 4
        || !ascii_field(r, card->other, sizeof card->other, card->platform == 4)
        || (card->platform != 4 && *card->other) || !r->n || (card->input = mp_net_rd_u8(r)) > 5
        || !ascii_field(r, card->version, sizeof card->version, 1)
        || !ascii_field(r, card->build, sizeof card->build, 1) || !r->n
        || (card->official = mp_net_rd_u8(r)) > 1) {
        return 0;
    }
    return field(r, card->mods, sizeof card->mods) && !strcmp(card->mods, "none");
}

static int read_player(reader* r, chat_member* player, int party) {
    char name[129];
    player->session = mp_net_rd_i32(r);
    if (player->session <= 0 || !field(r, name, sizeof name) || r->n < 10
        || !mp_text_clean(player->name, (const uint8_t*)name, strlen(name), filtering())) {
        return 0;
    }
    player->game_id = game_id(player->session);
    player->account = (uint64_t)(uint32_t)mp_net_rd_i32(r) << 32;
    player->account |= (uint32_t)mp_net_rd_i32(r);
    player->client = mp_net_rd_u8(r);
    read_mutes(player);
    player->team = -1;
    return (party ? player->client < 24 : player->client == 255) && read_card(r, &player->card);
}

/* Game Over sorts slot numbers. Capture who played in each slot while the
 * map is loaded, before returning to a room can reassign the seats. Keep
 * only identity here so hiding a public card takes effect immediately. */
static void match_seats(void) {
    for (int slot = 0; slot < 24; ++slot) {
        const struct openrac_online_seat* seat = &openrac_online.seats[slot];
        const chat_member* p = sender_of(seat->session);
        if (p) {
            openrac_online.results[slot].session = p->session;
            openrac_online.results[slot].local = seat->local;
            openrac_online.results[slot].account = p->account;
        }
    }
}

/* Membership, host and seat updates come from one snapshot. Roster events
 * are generated locally so users cannot send a system notification. */
static void publish_roster(struct chat_roster* next) {
    if (roster.count && !!roster.host == !!next->host) {
        for (int i = 0; i < roster.count; i++) {
            if (!chat_lookup(next->members, next->count, roster.members[i].session)) {
                chat_log("leave", roster.members[i].session, roster.members[i].client);
                announce(roster.members[i].session, 0);
                /* In a match the map prints its own departure line (text 0x1877,
                 * func_L39_006702A0): "<name> has left the game.". */
                if (!openrac_online.match) {
                    system_line(roster.members + i, "left");
                }
            }
        }
        for (int i = 0; i < next->count; i++) {
            const chat_member* previous = sender_of(next->members[i].session);
            if (previous) {
                next->last_message[i] = roster.last_message[previous - roster.members];
            } else {
                chat_log("join", next->members[i].session, next->members[i].client);
                if (announce(next->members[i].session, 1)) {
                    system_line(next->members + i, "joined");
                }
            }
        }
        if (roster.host != next->host) {
            system_line(chat_lookup(next->members, next->count, next->host), "is now host");
        }
    }
    openrac_online.voice.revision = 0; /* Await the corresponding voice audience. */
    if (roster.host != next->host || memcmp(roster.seats, next->seats, sizeof roster.seats)) {
        mp_ping_clear();
    }
    roster = *next;
    openrac_online.host = next->host;
    openrac_online.count = next->count;
    memcpy(openrac_online.members, next->members, sizeof next->members);
    memcpy(openrac_online.seats, next->seats, sizeof next->seats);
    if (openrac_online.match && next->host) {
        match_seats();
    }
    chat_log("roster", next->host, next->count);
}

/* A pre-extension server already stamps CHAT with the session from PARTY_INFO.
 * Keep mute and display available, without inventing teams or public cards. */
static void legacy_roster(void) {
    if (roster.host == room.host && roster.count == room.count) {
        int i = 0;
        while (i < room.count && room.m[i].id == roster.members[i].session) {
            i++;
        }
        if (i == room.count) {
            return;
        }
    }
    struct chat_roster next = {.host = room.host, .count = room.count};
    for (int i = 0; i < room.count; i++) {
        chat_member* player = next.members + i;
        player->session = room.m[i].id;
        player->game_id = game_id(player->session);
        player->client = room.m[i].index;
        player->team = -1;
        read_mutes(player);
        snprintf(player->name, sizeof player->name, "%s", room.m[i].name);
    }
    publish_roster(&next);
}

/* Validate every member and local ordinal before replacing the previous snapshot.
 * A malformed update must never assign a message or card to a recycled slot. */
static int read_roster(reader r) {
    struct chat_roster next = {0};
    next.host = mp_net_rd_i32(&r);
    next.count = mp_net_rd_u8(&r);
    if (!next.count || next.count > (next.host ? 24 : 32)) {
        return 0;
    }
    unsigned clients = 0;
    for (int i = 0; i < next.count; i++) {
        chat_member* player = next.members + i;
        if (!read_player(&r, player, next.host) || chat_lookup(next.members, i, player->session)) {
            return 0;
        }
        if (next.host) {
            const unsigned bit = 1u << player->client;
            if (clients & bit) {
                return 0;
            }
            clients |= bit;
        }
    }
    if (!r.n || !chat_lookup(next.members, next.count, srv.session)
        || (next.host && !chat_lookup(next.members, next.count, next.host))) {
        return 0;
    }
    const int seats = mp_net_rd_u8(&r);
    if (seats > (next.host ? 24 : 0) || r.n != (size_t)seats * 7) {
        return 0;
    }
    int locals[24] = {0};
    for (int i = 0; i < seats; i++) {
        const int32_t id = mp_net_rd_i32(&r);
        chat_member* player = chat_lookup(next.members, next.count, id);
        const int local = mp_net_rd_u8(&r);
        const int slot = mp_net_rd_u8(&r);
        const int team = mp_net_rd_u8(&r);
        if (!player || slot >= 24 || next.seats[slot].session || local >= 4
            || locals[player->client]++ != local || (team > 7 && team != 255)) {
            return 0;
        }
        next.seats[slot].session = id;
        next.seats[slot].local = local;
        next.seats[slot].team = team == 255 ? -1 : team;
        player->team = team == 255 || (local && player->team != team) ? -1 : team;
    }
    publish_roster(&next);
    return 1;
}

/* func_L39_0067F210 treats a type 1 N/R line as a lobby command. Build a new zeroed
 * 1/0x3C notice, including type 0 at +0x3C. The keyboard already echoed our line. */
static void deliver(const chat_member* player, int channel, int quick, const char* text) {
    chat_line line =
        {.sender = player->session,
         .team = player->team,
         .channel = channel,
         .quick = quick,
         .card = player->card};
    snprintf(line.name, sizeof line.name, "%s", player->name);
    snprintf(line.text, sizeof line.text, "%s", text);
    history(line);
    if (lobby.connected && openrac_game_loaded_overlay() == 39 && player->session != srv.session
        && channel != CHAT_TEAM) {
        uint8_t notice[0x80] = {0};
        put32(notice + 0x18, game_id(player->session));
        mp_text_game((char*)notice + 0x1c, 32, player->name);
        mp_text_game((char*)notice + 0x40, 64, text);
        mp_net_lobby_push(1, 0x3c, notice, sizeof notice);
    }
    chat_log("receive", player->session, channel);
}

static int read_line(int packet, reader r, int32_t id) {
    char text[129];
    int channel = CHAT_PARTY, format = 0;
    int32_t message = 0;
    const chat_member* player = sender_of(id);
    chat_member legacy = {.session = id, .team = -1};
    if (packet == PACKET_CHAT) {
        const member* old = mp_net_room_member(id);
        const size_t length = r.n >= 2 ? (size_t)mp_net_rd_u16(&r) : 0;
        if (!old || !room.in || !length || length != r.n) {
            return 0;
        }
        if (!player) {
            snprintf(legacy.name, sizeof legacy.name, "%s", old->name);
            read_mutes(&legacy);
            player = &legacy;
        }
    } else {
        if (r.n < 7 || !player) {
            return 0;
        }
        channel = mp_net_rd_u8(&r);
        format = mp_net_rd_u8(&r);
        message = mp_net_rd_i32(&r);
        if ((!message && (format || channel != CHAT_PARTY))
            || (message && roster.last_message[player - roster.members] == message)) {
            return 0;
        }
        if (channel > CHAT_TEAM || format > 1 || !!roster.host != (channel != CHAT_LOBBY)) {
            return 0;
        }
        const chat_member* self = sender_of(srv.session);
        if (channel == CHAT_TEAM && (!self || self->team < 0 || player->team != self->team)) {
            return 0;
        }
    }
    if (player->muted || !openrac_game_option("game_chat", 1)
        || (!format && openrac_game_option("game_quick_only", 0))) {
        return 0;
    }
    if (format) {
        if (r.n != 1 || r.p[0] >= 8) {
            return 0;
        }
        deliver(player, channel, r.p[0], mp_text_quick(openrac_game_language, r.p[0]));
    } else {
        if (!mp_text_clean(text, r.p, r.n, filtering())) {
            return 0;
        }
        deliver(player, channel, -1, text);
    }
    if (packet == PACKET_CHAT2) {
        mp_filters_delivered(id, message);
    }
    if (message) {
        roster.last_message[player - roster.members] = message;
    }
    return 1;
}

/* Never infer eligibility from a missing team. Packet 21 is also sent on a phase
 * change when the same seats become private, before any new speech can play. */
static int voice_roster(reader r) {
    int states[32] = {0};
    if (r.n < 6 || !roster.host) {
        return 0;
    }
    const int32_t revision = mp_net_rd_i32(&r);
    const int mode = mp_net_rd_u8(&r);
    const int count = mp_net_rd_u8(&r);
    if (revision <= 0 || mode > 2 || count > roster.count || r.n != 5u * count) {
        return 0;
    }
    for (int i = 0; i < count; i++) {
        const chat_member* peer = sender_of(mp_net_rd_i32(&r));
        const int allowed = mp_net_rd_u8(&r);
        if (!peer || allowed > 1 || states[peer - roster.members]) {
            return 0;
        }
        states[peer - roster.members] = 1 + allowed;
    }
    for (int i = 0; i < roster.count; i++) {
        openrac_online.members[i].voice = states[i];
    }
    openrac_online.voice.revision = (uint32_t)revision;
    openrac_online.voice.mode = mode;
    chat_log("voice-roster", srv.session, revision);
    return 1;
}

void mp_chat_receive(int packet, reader body) {
    if (!openrac_online.active || (packet != PACKET_CHAT && !srv.chat)) {
        return;
    }
    if (packet == PACKET_VOICE_ROSTER) {
        if (!voice_roster(body)) {
            openrac_online.voice.revision = 0;
            chat_log("drop=voice-roster", srv.session, (int)body.n);
        }
        return;
    }
    if (packet == PACKET_ROSTER) {
        if (!read_roster(body)) {
            chat_log("drop=roster", srv.session, (int)body.n);
        }
        return;
    }
    const int32_t id = mp_net_rd_i32(&body);
    if (packet == PACKET_CARD) {
        chat_member* player = sender_of(id);
        chat_card card;
        if (!player || !read_card(&body, &card) || body.n) {
            chat_log("drop=card", id, (int)body.n);
            return;
        }
        player->card = card;
        openrac_online.members[player - roster.members].card = card;
        if (card.visibility < 2) {
            for (int i = 0; i < openrac_online.lines; ++i) {
                if (openrac_online.history[i].sender == id) {
                    openrac_online.history[i].card = card;
                }
            }
        }
    } else if (!read_line(packet, body, id)) {
        if (packet == PACKET_CHAT2) {
            mp_filters_delivered(0, 0);
        }
        chat_log("drop=line", id, packet);
    }
}

/* Publish only the last device in the debounce interval. Mod admission has
 * already refused every nonempty inventory before opening the game link. */
static void send_card(int input, int visible) {
    const char* label = "";
#if defined(__ANDROID__)
    const int platform = 3;
#elif defined(_WIN32)
    const int platform = 0;
#elif defined(__APPLE__) && !defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
    const int platform = 2;
#elif defined(__linux__)
    const int platform = 1;
#else
    const int platform = 4;
    char target[17];
    snprintf(target, sizeof target, "%.16s", OPENRAC_CARD_TARGET);
    label = target;
#endif
    openrac_online.filters.platform = platform;
    mp_net_srv_begin(PACKET_CARD, -1);
    mp_net_srv_u8(platform);
    mp_net_srv_text(label);
    mp_net_srv_u8(input);
    mp_net_srv_text(openrac_online.version ? openrac_online.version : NET_VERSION);
    mp_net_srv_text(openrac_build_commit());
    mp_net_srv_u8(OPENRAC_CARD_OFFICIAL);
    mp_net_srv_text("none");
    mp_net_srv_u8(visible);
    mp_net_srv_end();
    chat_log("card", srv.session, visible);
}

/* BuildViewMatrices leaves the actual eye and left axis here even for a spectator.
 * func_L39_00575CC8 looks up each character through the wide players table. Never
 * follow a character pointer while the next program is replacing the overlay. */
static void voice_tick(void) {
    struct openrac_voice_scene* view = &openrac_online.voice;
    if (!openrac_online.voice_tick) {
        return;
    }
    /* PARTY_INFO is queued for DME and can trail the roster in the same TLS read. */
    view->admitted = room.in && room.host == roster.host && roster.host != 0;
    view->spatial = 0;
    if (view->admitted && view->revision && view->mode == 1 && openrac_online.match && !room.loading
        && dme.heroes_ready && openrac_game_option("game_voice", 0)) {
        const gaddr rows = OPENRAC_LDATA(39, RAC3_LADDR(39, 0x0024DE20u));
        if (rows >= 0x20u && rows <= GUEST_RAM_SIZE - 0x30u) {
            memcpy(view->eye, G(rows - 0x20u), sizeof view->eye);
            memcpy(view->left, G(rows + 0x10u), sizeof view->left);
            view->spatial = 1;
        }
        for (int slot = 0; slot < 24; slot++) {
            const gaddr hero = rac3_mp_wide_player(slot);
            view->heroes[slot].valid = hero && hero < GUEST_RAM_SIZE - 0xB0u;
            if (view->heroes[slot].valid) {
                memcpy(view->heroes[slot].position, G(hero + 0xA0u), 3 * sizeof(float));
            }
        }
    }
    openrac_online.voice_tick(mp_net_log());
}

void mp_chat_tick(void) {
    if (!openrac_online.active || !srv.stream || srv.login != LOGIN_READY) {
        return;
    }
    const int overlay = openrac_game_loaded_overlay();
    const int match = room.in && overlay >= 40 && overlay <= 55;
    if (match && !openrac_online.match) {
        memset(openrac_online.results, 0, sizeof openrac_online.results);
        match_seats();
    }
    openrac_online.match = match;
    mp_panel_tick();
    if (overlay != 39 || !room.in) {
        openrac_online.staging = 0;
        openrac_online.room_chat.pending = 0;
    }
    if (!srv.chat) {
        legacy_roster();
        return;
    }
    mp_ping_tick();
    voice_tick();
    const int input = openrac_online.input;
    const int visible = !!openrac_game_option("game_card_visible", 1);
    if (sending.input != input || sending.visible != visible) {
        const int64_t now = mp_net_host_ms();
        if (sending.input < 0 || now - sending.card_at >= 2100) {
            sending.input = input;
            sending.visible = visible;
            sending.card_at = now;
            send_card(input, visible);
        }
    }
}

void mp_chat_open(void) {
    openrac_online.active = 1;
    openrac_online.extended = srv.chat;
    openrac_online.session = srv.session;
    openrac_online.send = chat_send;
    openrac_online.mute = toggle_mute;
    openrac_online.filters.actions = mp_filters_count();
    openrac_online.filters.label = srv.filters ? mp_filters_label : NULL;
    openrac_online.filters.run = mp_filters_secure() ? mp_filters_action : NULL;
    openrac_online.mute_ping = toggle_ping;
    openrac_online.now = mp_net_host_ms;
    for (int i = 0; i < 8; i++) {
        openrac_online.quick[i] = mp_text_quick(openrac_game_language, i);
    }
    memset(&sending, 0, sizeof sending);
    sending.input = -1;
    sending.credit = 4500;
    sending.credit_at = mp_net_host_ms();
    mp_chat_tick();
}

void mp_chat_close(void) {
    mp_filters_reset();
    openrac_online.filters.label = NULL;
    openrac_online.filters.run = NULL;
    if (openrac_online.voice_close) {
        openrac_online.voice_close(0);
    }
    memset(&openrac_online.hud, 0, sizeof openrac_online.hud);
    memset(&openrac_online.voice, 0, sizeof openrac_online.voice);
    openrac_online.active = openrac_online.match = openrac_online.extended = 0;
    openrac_online.staging = 0;
    openrac_online.room_chat.pending = 0;
    openrac_online.count = 0;
    openrac_online.session = openrac_online.host = 0;
    mp_ping_clear();
    memset(&roster, 0, sizeof roster);
    memset(&announced, 0, sizeof announced);
    memset(openrac_online.seats, 0, sizeof openrac_online.seats);
    memset(openrac_online.results, 0, sizeof openrac_online.results);
    for (int i = 0; i < 64; i++) {
        if (!muted[i].account) {
            memset(muted + i, 0, sizeof muted[i]);
        }
    }
}

/* A dropped link retains scrollback. An explicit logout may switch users. */
void mp_chat_logout(void) {
    mp_filters_logout();
    if (openrac_online.voice_close) {
        openrac_online.voice_close(1);
    }
    openrac_online.lines = 0;
    memset(openrac_online.history, 0, sizeof openrac_online.history);
    memset(muted, 0, sizeof muted);
}
