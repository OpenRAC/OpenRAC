/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Up Your Arsenal's online room, owned by the port: the players, their names, clans, teams,
 * skins and READY, the host's START and its countdown, and the match's results. The design is in
 * port/game/rac3-pal/docs/MP_ROOMS.md, section 3.
 *
 * Who is in the room is the server's (its party: PARTY_INFO, JOINED, LEFT, SLOTS, HOST_CHANGED);
 * each member's DME client index is its stable slot there. The settings slot a client plays in is
 * the one the host's join handler gave it (channel 16, func_0019A6F8 in rac3-decomp's
 * src/mp_core/net/room_callbacks.c, which takes the first empty slot): the room reads it from the settings'
 * client words each frame and keys each player by client and local ordinal. A client may hold two settings
 * slots (two local players), so a slot is not a client.
 *
 * The index spaces (session id, party order, DME client, net list position, settings slot, staging
 * row, local index) are told apart in port/game/rac3-pal/docs/MP_ROOMS.md, section 2.
 *
 * Everything else is the room's, and the host's room decides it:
 *
 * - a player's name is its account's, its clan its own, its team and skin its choices (a new
 *   player starts with the ones the admission gave it);
 * - READY: chosen in the front end (mp_front_drive.c), on any console; a joiner asks the host's room
 *   (RELAY_ROOM_REQUEST), whose answer every console gets in the room's state (RELAY_ROOM_STATE);
 *   a new player in the room clears every joiner's READY, as the game's own rule does;
 * - START: the host's, when every joiner is ready; the room then writes the settings object for
 *   the match and the game's own START runs (its countdown, +0x174, is the room's countdown);
 * - PLAY AGAIN: after a match the room stays, and its host opens it again for everyone
 *   (rac3_room_reopen); the players come back from their results one by one;
 * - the results: the map leaves them in the results block (and the port's companions past 8), where
 *   the online menus read them.
 *
 * The settings object (OBJECT_GAME_SETTINGS and its companion past 8 slots) is what the map and the
 * match read: the host's room writes each slot's name, clan, team, skin and state there as they
 * change, and all of them again at START; the host publishes the object through mp_netobj.c, so
 * every console's map reads the same. The game's own staging code no longer moves a slot: its
 * slot update (L39_006D4ED8) and its slot searches (L39_006C4788, L39_006C46F0, L39_006C45C8) are
 * answered here from the room (mp/libraries.tsv), for every admitted player. */
#include <rac3_version.h>

#include "mp_custom_map.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "openrac/game_host.h"

int32_t rac3_mp_net_session(void);
int32_t rac3_mp_net_host(void);
int rac3_mp_net_client_of(int32_t session);

/* The settings object's data ($gp - 0x6980), its arrays (slot entries through mp_wide.c, which
 * keeps slots 8-23), the player count, the match's start time and the team-play flag; the net
 * block's room clock (dme_get_time, copied each frame, milliseconds). The offsets are the fields
 * of MpGameSettings and MpNetworkState (seen in game code: rac3-decomp's include/structs/mp_net.h,
 * func_00199C80 and func_0019A4D0). */
#define GS_POINTER RAC3_MADDR(0x00241640u)
#define GS_NAME 0x000u
#define GS_CLAN 0x080u
#define GS_SKIN 0x0C0u
#define GS_TEAM 0x0D0u
#define GS_CLIENT 0x0E0u
#define GS_STATE 0x0F0u
#define GS_PLAYERS 0x178u
#define GS_MAP_START 0x170u
#define GS_MATCH_START 0x174u
#define GS_TEAM_PLAY 0x19Du
#define NET_CLOCK (RAC3_MADDR(0x001A5CD0u) + 0x128u)

/* Slot states: joined, ready, START pressed (slot 0). The game's list is in MP_PROTOCOL.md 4.5.1;
 * 1-5 are leave requests and the host's answers, 8 is a map loaded (seen in game code: func_0019A4D0). */
#define STATE_JOINED 0
#define STATE_READY 6
#define STATE_STARTED 7

/* net_set_world_status(status) (rac3-decomp, src/mp_core/net/world_status.c): what the next report
 * says of the game, 1 in staging and 2 from START. */
#ifdef RAC3_PAL
#define SET_WORLD_STATUS 0x0019B5E8u
#else
#define SET_WORLD_STATUS 0x0019B728u
#endif
#define WORLD_STAGING 1

#define MENU_PROGRAM 39 /* level 39: the lobby; 40-53 are the maps */

/* RELAY_ROOM_STATE: version, width, count, then per player its client, ready, team, skin, clan,
 * name. RELAY_ROOM_REQUEST: an op, the sender's local index, then the value(s). The byte offsets
 * are those of mp_protocol.h's description of the two kinds; a team, a skin and a state are 16-bit
 * little-endian words. */
#define STATE_VERSION 1
#define STATE_HEADER_BYTES 3 /* version, width, count */
#define STATE_COUNT_AT 2
#define RECORD_CLIENT 0
#define RECORD_READY 1
#define RECORD_TEAM 2
#define RECORD_SKIN 4
#define RECORD_CLAN 6
#define RECORD_NAME (RECORD_CLAN + RAC3_ROOM_CLAN)
#define STATE_PLAYER_BYTES (1 + 1 + 2 + 2 + RAC3_ROOM_CLAN + RAC3_ROOM_NAME)
#define STATE_BYTES (STATE_HEADER_BYTES + RAC3_ROOM_MAX * (STATE_PLAYER_BYTES + 8))
#define REQUEST_LOCAL 1
#define REQUEST_TEAM 2
#define REQUEST_SKIN 4
#define REQUEST_STATE 6
#define REQUEST_LEGACY_BYTES 8
#define REQUEST_BYTES 37
#define EDIT_TEAM 1
#define EDIT_SKIN 2
#define EDIT_READY 4
#define EDIT_IDENTITY 8
#define REOPEN_ASK_MS 1000
#define RESEND_FRAMES 150 /* the host's state again after this many DME updates, unchanged */

/* The ops of RELAY_ROOM_REQUEST. */
enum {
    REQUEST_SLOT = 1 /* local, team, skin, state: a slot's change, as L39_006D4ED8 makes it */
};

/* A console can have two independent votes. Acknowledgements let the local UI
 * compose rapid changes while an older copy of the host's state is in flight. */
typedef struct {
    rac3_room_player p, pending;
    uint32_t sent, ack;
    int admitted;
} player;

static struct {
    int width;
    player players[RAC3_ROOM_MAX][2];
    int slot_client[RAC3_ROOM_MAX], local[RAC3_ROOM_MAX];
    uint8_t sent[STATE_BYTES];
    int sent_length, members_changed, since_sent;
    int results; /* 1 once the lobby shows the results of the match */
    int started_logged;
} stage;

int rac3_room_active(void) {
    return rac3_mp_net_session() != 0 && rac3_mp_net_host() != 0
           && rac3_mp_net_client_of(rac3_mp_net_session()) >= 0;
}

int rac3_room_is_host(void) {
    return rac3_room_active() && rac3_mp_net_host() == rac3_mp_net_session();
}

int rac3_room_my_client(void) {
    return rac3_room_active() ? rac3_mp_net_client_of(rac3_mp_net_session()) : -1;
}

/* Returns the settings object's address, 0 when the game has none. */
static gaddr gs(void) {
    return GREF(gaddr, GS_POINTER);
}

/* Slot `slot`'s entry of the settings' array at `offset` (0: no settings object). */
static gaddr at(uint32_t offset, int slot) {
    return gs() != 0 ? rac3_mp_wide_settings(offset, slot) : 0;
}

/* Writes `text` into the game's `size`-byte field at `to`, cut to fit and zero-padded. */
static void put_name(gaddr to, const char* text, size_t size) {
    memset(G(to), 0, size);
    snprintf((char*)G(to), size, "%s", text);
}

/* The game sends its memory card profile's name, which the player never chose when the launcher made
 * the profile. The server's name for the account wins, and the second seat follows it as the game's
 * own join request does. `sent` is used only for a member the server gave no name. */
static void take_name(player* p, int local, const char* sent) {
    const member* m = mp_net_room_member(p->p.session);
    char account[33] = "", name[33];

    if (m) {
        mp_text_account(account, sizeof account, m->name);
    }

    /* No account name: the game's own stays, unless it says nothing. */
    if (!*account) {
        if (*sent && strncmp(sent, "(null)", 6)) {
            mp_text_name(p->p.name, sizeof p->p.name, sent, p->p.name);
        }

        return;
    }

    snprintf(name, sizeof name, local ? "%.13s 2" : "%.15s", account);
    mp_text_name(p->p.name, sizeof p->p.name, name, NULL);
}

/* Session identity survives a hole in the settings, while a replacement in
 * the same stable client slot starts with empty votes and no pending edits. */
static void read_members(void) {
    stage.width = room.capacity;

    for (int c = 0; c < RAC3_ROOM_MAX; c++) {
        const member* m = mp_net_room_member_at(c);
        player* pair = stage.players[c];

        if (!m || m->excluded || pair[0].p.session != m->id) {
            memset(pair, 0, sizeof stage.players[c]);

            if (m && !m->excluded) {
                for (int local = 0; local < 2; local++) {
                    pair[local].p.present = 1;
                    pair[local].p.session = m->id;
                }
            }
        }

        /* The server may name a player after they came in. */
        for (int local = 0; local < 2 && pair[local].p.present; local++) {
            take_name(&pair[local], local, "");
        }
    }
}

/* func_0019A4D0 and channel 9 both count matching settings slots from zero. */
static void read_slots(void) {
    int used[RAC3_ROOM_MAX] = {0};

    for (int s = 0; s < RAC3_ROOM_MAX; s++) {
        const gaddr client = s < stage.width ? at(GS_CLIENT, s) : 0;
        const int c = client ? GREF(int16_t, client) : -1;

        stage.slot_client[s] = -1;

        if (c >= 0 && c < stage.width && used[c] < 2) {
            stage.slot_client[s] = c;
            stage.local[s] = used[c]++;
        }
    }
}

static player* player_at(int slot) {
    const int c = rac3_room_slot_client(slot);

    return c >= 0 && stage.players[c][0].p.present ? &stage.players[c][stage.local[slot]] : NULL;
}

/* Returns the slot of the `local`-th of `client`'s slots, -1 when it has fewer. */
static int slot_of(int client, int local) {
    /* Count this client's slots in slot order. */
    for (int s = 0; s < stage.width; s++) {
        /* The client's `local`-th slot is the one asked for. */
        if (stage.slot_client[s] == client && local-- == 0) {
            return s;
        }
    }

    return -1;
}

/* ---- The host's room: its writes into the settings ---- */

/* Slot `slot` of the settings as the room has its player. `with_state` also writes READY (a
 * slot's state below START: ready, or joined when the room has it not ready). */
static void write_slot(int slot, const player* p, int with_state) {
    put_name(at(GS_NAME, slot), p->p.name, RAC3_ROOM_NAME);
    put_name(at(GS_CLAN, slot), p->p.clan, RAC3_ROOM_CLAN);
    GREF(int16_t, at(GS_TEAM, slot)) = p->p.team;
    GREF(int16_t, at(GS_SKIN, slot)) = p->p.skin;

    /* READY goes into the slot's state only when the caller asks for it. */
    if (with_state) {
        const gaddr state = at(GS_STATE, slot);
        const int16_t now = GREF(int16_t, state);

        /* START and the map's states are the game's; a leave or a kick (1-5) too. */
        if (now == STATE_JOINED || now == STATE_READY) {
            GREF(int16_t, state) = p->p.ready ? STATE_READY : STATE_JOINED;
        }
    }
}

/* func_00199C48 derives an individual Deathmatch team from the settings
 * slot. Siege and CTF have exactly two sides. */
static int team_for(int slot, int team) {
    const int mode = GREF(int32_t, gs() + 0x180);

    if (mode == 2 && !rac3_room_team_play()) {
        return slot;
    }

    return team >= 0 && team < (mode == 2 ? 8 : 2) ? team : 0;
}

static int staging(void) {
    return gs() && openrac_game_loaded_overlay() == MENU_PROGRAM && !mp_net_match_locked();
}

/* A clan tag is four letters. One with a code that draws a button icon is left out. */
static void take_clan(player* p, const char* tag) {
    memset(p->p.clan, 0, sizeof p->p.clan);

    for (int i = 0; i < 4 && tag[i]; i++) {
        if ((uint8_t)tag[i] < 32 || tag[i] == 127) {
            memset(p->p.clan, 0, sizeof p->p.clan);
            return;
        }

        p->p.clan[i] = tag[i];
    }
}

/* Take each initial name, tag, team and skin from its own retail admission. With `balance` the
 * room chooses the team: the smaller side, or the team of the other player on that console. */
static void admit(int slot, player* p, int balance) {
    char name[RAC3_ROOM_NAME] = {0};

    memcpy(name, G(at(GS_NAME, slot)), sizeof name - 1);
    take_name(p, stage.local[slot], name);
    take_clan(p, G(at(GS_CLAN, slot)));
    p->p.skin = GREF(int16_t, at(GS_SKIN, slot));

    if (p->p.skin < 0 || p->p.skin >= 22) {
        p->p.skin = 0;
    }

    p->p.team = team_for(slot, GREF(int16_t, at(GS_TEAM, slot)));
    p->p.ready = GREF(int16_t, at(GS_STATE, slot)) == STATE_READY;

    const player* first = &stage.players[stage.slot_client[slot]][0];

    /* Two players of one console see each other's screen, so the second starts in the first's
     * team. */
    if (balance && rac3_room_team_play() && p != first && first->admitted) {
        p->p.team = first->p.team;
    } else if (balance && rac3_room_team_play()) {
        int sides[2] = {0};

        for (int s = 0; s < stage.width; s++) {
            const player* other = player_at(s);

            if (other && other != p && other->admitted && (unsigned)other->p.team < 2) {
                sides[other->p.team]++;
            }
        }

        p->p.team = sides[1] < sides[0];
    }

    p->admitted = 1;

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: admit session=%d client=%d local=%d slot=%d team=%d skin=%d\n",
            p->p.session,
            stage.slot_client[slot],
            stage.local[slot],
            slot,
            p->p.team,
            p->p.skin
        );
    }
}

/* Update votes only in staging. Counts and the start deadline belong to the map after START. */
static void host_frame(void) {
    int fresh = 0;

    for (int c = 0; c < stage.width; c++) {
        for (int local = 0; local < 2; local++) {
            player* p = &stage.players[c][local];
            const int slot = slot_of(c, local);

            if (slot < 0) {
                p->admitted = 0;
            } else if (p->p.present && !p->admitted) {
                admit(slot, p, 1);
                fresh = 1;
            }
        }
    }

    for (int s = 0; s < stage.width; s++) {
        player* p = player_at(s);

        if (p) {
            if (fresh) {
                p->p.ready = 0;
            }

            p->p.team = team_for(s, p->p.team);
            write_slot(s, p, 1);
        }
    }
}

/* In staging only, move the successor's first slot to the vacated START sentinel.
 * Preserve all ten arrays, including ratings and reservations. In play the sentinel
 * stays in place and PlayerData.slot never changes. */
void rac3_room_host_changed(int locked) {
    if (!gs()) {
        return;
    }

    read_members();
    read_slots();
    stage.members_changed = 1;

    if (locked) {
        return;
    }

    const int slot = slot_of(mp_net_room_index_of(room.host), 0);

    if (slot > 0 && stage.slot_client[0] < 0) {
        static const uint16_t offsets[] =
            {0, 0x80, 0xC0, 0xD0, 0xE0, 0xF0, 0x100, 0x110, 0x130, 0x150};
        static const uint8_t strides[] = {16, 8, 2, 2, 2, 2, 2, 4, 4, 4};

        for (unsigned i = 0; i < sizeof strides; i++) {
            uint8_t tmp[16];
            void* a = G(at(offsets[i], 0));
            void* b = G(at(offsets[i], slot));

            memcpy(tmp, a, strides[i]);
            memcpy(a, b, strides[i]);
            memcpy(b, tmp, strides[i]);
        }

        read_slots();
    }

    for (int s = 0; s < stage.width; s++) {
        player* p = player_at(s);

        if (p) {
            admit(s, p, 0);
            p->sent = p->ack;
        }
    }
}

/* The player slot `slot` sends in the state, NULL for none. The server and the guests refuse a
 * state that names a member who is away, so its slots stay out until it is back or gone. */
static const player* packed_at(int slot) {
    const player* p = player_at(slot);
    const member* m = p ? mp_net_room_member_at(stage.slot_client[slot]) : NULL;

    return m && !m->away && p->admitted ? p : NULL;
}

/* Keep the original record size. Bit 7 selects the sibling, so an old reader
 * skips that record. An optional tail binds each vote to its session and request. */
static int pack(uint8_t* out) {
    int count = 0;
    int n = STATE_HEADER_BYTES;

    out[0] = STATE_VERSION;
    out[1] = (uint8_t)stage.width;

    for (int slot = 0; slot < stage.width; slot++) {
        const player* p = packed_at(slot);

        if (!p) {
            continue;
        }

        out[n + RECORD_CLIENT] = (uint8_t)(stage.slot_client[slot] | stage.local[slot] << 7);
        out[n + RECORD_READY] = p->p.ready;
        put16(out + n + RECORD_TEAM, p->p.team);
        put16(out + n + RECORD_SKIN, p->p.skin);
        memcpy(out + n + RECORD_CLAN, p->p.clan, RAC3_ROOM_CLAN);
        memcpy(out + n + RECORD_NAME, p->p.name, RAC3_ROOM_NAME);
        n += STATE_PLAYER_BYTES;
        count++;
    }

    out[STATE_COUNT_AT] = (uint8_t)count;

    for (int slot = 0; slot < stage.width; slot++) {
        const player* p = packed_at(slot);

        if (p) {
            put32(out + n, p->p.session);
            put32(out + n + 4, (int32_t)p->ack);
            n += 8;
        }
    }

    return n;
}

/* Receive only complete copies of the host's state. The v1 width was the
 * physical table width, which is eight even for smaller rooms. */
static void unpack(const uint8_t* in, int length) {
    if (length < STATE_HEADER_BYTES || in[0] != STATE_VERSION
        || (in[1] != stage.width && !(in[1] == 8 && stage.width < 8))) {
        mp_net_drop(room.host, RELAY_ROOM_STATE, -1, "room-header");
        return;
    }

    const int count = in[STATE_COUNT_AT];
    const int end = STATE_HEADER_BYTES + count * STATE_PLAYER_BYTES;

    if (count > stage.width || (length != end && length != end + 8 * count)) {
        mp_net_drop(room.host, RELAY_ROOM_STATE, -1, "room-length");
        return;
    }

    for (int k = 0; k < count; k++) {
        const int n = STATE_HEADER_BYTES + k * STATE_PLAYER_BYTES;
        const int c = in[n + RECORD_CLIENT] & 127;
        const int local = in[n + RECORD_CLIENT] >> 7;

        if (c >= stage.width || !stage.players[c][local].p.present) {
            mp_net_drop(room.host, RELAY_ROOM_STATE, -1, "room-client");
            return;
        }

        player* p = &stage.players[c][local];
        const uint32_t ack = length == end ? p->sent : (uint32_t)get32(in + end + 8 * k + 4);

        if (length > end && (get32(in + end + 8 * k) != p->p.session || ack < p->ack)) {
            mp_net_drop(room.host, RELAY_ROOM_STATE, -1, "room-stale");
            return;
        }
    }

    /* Commit only after every sibling and acknowledgement checked out. */
    for (int k = 0; k < count; k++) {
        const int n = STATE_HEADER_BYTES + k * STATE_PLAYER_BYTES;
        const unsigned tag = in[n + RECORD_CLIENT];
        player* p = &stage.players[tag & 127][tag >> 7];

        p->ack = length == end ? p->sent : (uint32_t)get32(in + end + 8 * k + 4);
        p->admitted = 1;
        p->p.ready = in[n + RECORD_READY] != 0;
        memcpy(&p->p.team, in + n + RECORD_TEAM, 2);
        memcpy(&p->p.skin, in + n + RECORD_SKIN, 2);
        take_clan(p, (const char*)in + n + RECORD_CLAN);
        char name[RAC3_ROOM_NAME] = {0};

        memcpy(name, in + n + RECORD_NAME, sizeof name - 1);
        take_name(p, tag >> 7, name);
    }
}

/* The host's state to everyone when it changed, or when the members did (a newcomer has none). */
static void host_send(void) {
    uint8_t bytes[STATE_BYTES];
    const int n = pack(bytes);

    /* Again every few seconds: a console that came in late, or missed one, catches up. */
    if (++stage.since_sent < RESEND_FRAMES && !stage.members_changed && n == stage.sent_length
        && memcmp(bytes, stage.sent, (size_t)n) == 0) {
        return;
    }

    stage.since_sent = 0;
    stage.members_changed = 0;
    rac3_mp_net_room_send(0, RELAY_ROOM_STATE, bytes, n);
    memcpy(stage.sent, bytes, (size_t)n);
    stage.sent_length = n;
}

void rac3_room_members_changed(void) {
    stage.members_changed = 1;
}

/* The match reads its names from the settings: the HUD, the kill messages, the scores and the line
 * about a leaver. The host's copy can hold memory card names or any bytes, so each slot gets the
 * room's name for its player. */
static void repair_slot_names(void) {
    for (int s = 0; gs() && s < stage.width; s++) {
        const player* p = player_at(s);
        const gaddr field = at(GS_NAME, s);
        char name[RAC3_ROOM_NAME + 1] = {0}, clean[RAC3_ROOM_NAME];

        memcpy(name, G(field), RAC3_ROOM_NAME);

        /* Nobody plays here, or there is no name to write yet. */
        if (!p || (!*name && !*p->p.name)) {
            continue;
        }

        mp_text_name(clean, sizeof clean, *p->p.name ? p->p.name : name, NULL);

        if (strcmp(name, clean) != 0) {
            put_name(field, clean, RAC3_ROOM_NAME);
        }
    }
}

void rac3_room_frame(void) {
    if (!rac3_room_active()) {
        memset(&stage, 0, sizeof stage);
        return;
    }

    read_members();
    read_slots();
    repair_slot_names();

    if (!staging()) {
        if (gs() && mp_net_match_locked()) {
            stage.started_logged = 1;
        }

        return;
    }

    stage.results = 0;

    if (stage.started_logged) {
        stage.started_logged = 0;
        mp_net_obj_end_match();
        /* A host that changed in the match is no reason to leave the staging. */
        GREF(uint8_t, NET_BLOCK + 0x169) = 0;

        for (int s = 0; s < stage.width; s++) {
            player* p = player_at(s);

            if (p) {
                p->p.ready = 0;
                p->sent = p->ack;
            }
        }
    }

    if (rac3_room_is_host()) {
        host_frame();
        host_send();
    }
}

/* Apply only the fields edited, and only to the sender's own admitted ordinal.
 * Channel 17 handles map-loaded and leave transitions independently. */
static int apply_slot(int client, int local, const rac3_room_player* edit, int mask, uint32_t seq) {
    const int slot = slot_of(client, local);
    player* p = player_at(slot);

    if (!staging() || !p || !p->admitted || (seq && seq <= p->ack) || !mask
        || (mask & ~(EDIT_TEAM | EDIT_SKIN | EDIT_READY | EDIT_IDENTITY))) {
        return 0;
    }

    const int state = GREF(int16_t, at(GS_STATE, slot));

    if ((state != STATE_JOINED && state != STATE_READY)
        || ((mask & EDIT_SKIN) && (unsigned)edit->skin >= 22)) {
        return 0;
    }

    const rac3_room_player before = p->p;

    if (mask & EDIT_TEAM) {
        p->p.team = team_for(slot, edit->team);
    }

    if (mask & EDIT_SKIN) {
        p->p.skin = edit->skin;
    }

    if (mask & EDIT_IDENTITY) {
        take_name(p, local, edit->name);
        take_clan(p, edit->clan);
    }

    /* A legacy request carries the entire tuple. A simultaneous change
     * takes precedence over READY, as in func_L39_006C1730. */
    if (p->p.team != before.team || p->p.skin != before.skin || strcmp(p->p.name, before.name)
        || strcmp(p->p.clan, before.clan)) {
        p->p.ready = 0;
    } else if (mask & EDIT_READY) {
        p->p.ready = edit->ready;
    }

    if (seq) {
        p->ack = seq;
    }

    write_slot(slot, p, 1);

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: edit session=%d client=%d slot=%d local=%d ready=%d seq=%u\n",
            p->p.session,
            client,
            slot,
            local,
            p->p.ready,
            seq
        );
    }

    return 1;
}

/* ---- PLAY AGAIN ---- */

/* The match is over, and the room still holds its START. */
int rac3_room_after_match(void) {
    return rac3_room_active() && gs() != 0 && openrac_game_loaded_overlay() == MENU_PROGRAM
           && !room.started && mp_net_match_locked();
}

/* The host's: the settings go back to what func_00199C80 made them, with the same players. */
static void reopen(void) {
    for (int s = 0; s < stage.width; s++) {
        GREF(int16_t, at(GS_STATE, s)) = STATE_JOINED;
    }

    GREF(int32_t, gs() + GS_MAP_START) = -1;
    GREF(int32_t, gs() + GS_MATCH_START) = -1;
    GFN(void (*)(int), SET_WORLD_STATUS)(WORLD_STAGING);

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: room open again, host=%d\n", room.host);
    }
}

void rac3_room_receive(int kind, int32_t from, const uint8_t* bytes, int length) {
    read_members();
    read_slots();

    if (kind == RELAY_ROOM_REQUEST && rac3_room_is_host() && rac3_room_after_match()
        && length == REQUEST_LEGACY_BYTES && bytes[0] == REQUEST_SLOT) {
        reopen();
        return;
    }

    if (kind == RELAY_ROOM_STATE && from == room.host && !rac3_room_is_host()) {
        if (!mp_net_match_locked()) {
            unpack(bytes, length);
        } else {
            mp_net_drop(from, kind, -1, "staging-closed");
        }

        return;
    }

    if (kind == RELAY_ROOM_REQUEST && rac3_room_is_host() && staging()
        && (length == REQUEST_LEGACY_BYTES || length == REQUEST_BYTES)
        && bytes[0] == REQUEST_SLOT) {
        rac3_room_player edit = {0};
        int16_t state;

        memcpy(&edit.team, bytes + REQUEST_TEAM, 2);
        memcpy(&edit.skin, bytes + REQUEST_SKIN, 2);
        memcpy(&state, bytes + REQUEST_STATE, 2);
        edit.ready = state == STATE_READY;
        int mask = EDIT_TEAM | EDIT_SKIN | EDIT_READY;
        uint32_t seq = 0;

        if (length == REQUEST_BYTES) {
            mask = bytes[8];
            seq = (uint32_t)get32(bytes + 9);
            memcpy(edit.name, bytes + 13, RAC3_ROOM_NAME - 1);
            memcpy(edit.clan, bytes + 29, 4);
        }

        host_frame();

        if ((length == REQUEST_LEGACY_BYTES || seq)
            && (state == STATE_READY || state == STATE_JOINED)
            && apply_slot(mp_net_room_index_of(from), bytes[REQUEST_LOCAL], &edit, mask, seq)) {
            return;
        }
    }

    mp_net_drop(from, kind, -1, "staging-request");
}

/* Local feedback is speculative only until the host echoes this sequence.
 * Legacy hosts read the first eight bytes, so send the composed tuple there. */
static int request_slot(int local, rac3_room_player edit, int mask) {
    const int client = rac3_room_my_client();
    player* p = player_at(slot_of(client, local));

    if (!staging() || !p) {
        return 0;
    }

    if (rac3_room_is_host()) {
        if (!p->admitted) {
            host_frame();
        }

        return apply_slot(client, local, &edit, mask, 0);
    }

    p->pending = edit;
    p->sent++;
    uint8_t bytes[REQUEST_BYTES] = {REQUEST_SLOT, (uint8_t)local};

    put16(bytes + REQUEST_TEAM, edit.team);
    put16(bytes + REQUEST_SKIN, edit.skin);
    put16(bytes + REQUEST_STATE, edit.ready ? STATE_READY : STATE_JOINED);
    bytes[8] = (uint8_t)mask;
    put32(bytes + 9, (int32_t)p->sent);
    memcpy(bytes + 13, edit.name, RAC3_ROOM_NAME);
    memcpy(bytes + 29, edit.clan, RAC3_ROOM_CLAN);
    rac3_mp_net_room_send(room.host, RELAY_ROOM_REQUEST, bytes, sizeof bytes);

    return 1;
}

/* Select the local controller's last edit, including edits not yet echoed. */
static const rac3_room_player* local_choice(int local) {
    return rac3_room_player_at(slot_of(rac3_room_my_client(), local));
}

int rac3_room_reopen(void) {
    static int64_t next_ms;

    if (!rac3_room_after_match()) {
        return staging();
    }

    if (rac3_room_is_host()) {
        reopen();
        return 1;
    }

    /* The host takes a change of slot after the match for this. */
    const int64_t now = mp_net_host_ms();
    const rac3_room_player* p = local_choice(0);

    if (p != NULL && (now >= next_ms || next_ms > now + REOPEN_ASK_MS)) {
        uint8_t bytes[REQUEST_LEGACY_BYTES] = {REQUEST_SLOT, 0};

        put16(bytes + REQUEST_TEAM, p->team);
        put16(bytes + REQUEST_SKIN, p->skin);
        put16(bytes + REQUEST_STATE, STATE_JOINED);
        rac3_mp_net_room_send(room.host, RELAY_ROOM_REQUEST, bytes, sizeof bytes);
        next_ms = now + REOPEN_ASK_MS;
    }

    return 0;
}

int rac3_room_ready_here(void) {
    const rac3_room_player* first = local_choice(0);
    const rac3_room_player* second = local_choice(1);

    return first && first->ready && (!second || second->ready);
}

int rac3_room_toggle_ready(void) {
    const int ready = !rac3_room_ready_here();
    int taken = 0;

    /* The room's custom map is still on its way. */
    if (ready && !mp_custom_ready()) {
        return 0;
    }

    for (int local = 0; local < 2; local++) {
        const rac3_room_player* p = local_choice(local);

        if (p && p->ready != ready) {
            rac3_room_player edit = *p;

            edit.ready = ready;
            taken |= request_slot(local, edit, EDIT_READY);
        }
    }

    return taken;
}

void rac3_room_team_local(int local, int team) {
    const rac3_room_player* p = local_choice(local);

    if (p && rac3_room_team_play()) {
        rac3_room_player edit = *p;

        edit.team = (int16_t)team;
        edit.ready = 0;
        request_slot(local, edit, EDIT_TEAM);
    }
}

void rac3_room_skin_local(int local, int skin) {
    const rac3_room_player* p = local_choice(local);

    if (p && (unsigned)skin < 22) {
        rac3_room_player edit = *p;

        edit.skin = (int16_t)skin;
        edit.ready = 0;
        request_slot(local, edit, EDIT_SKIN);
    }
}

int rac3_room_ready_count(void) {
    int ready = 0;

    for (int s = 0; s < stage.width; s++) {
        const player* p = player_at(s);

        if (p && p->admitted && (p->p.ready || p->p.session == room.host)) {
            ready++;
        }
    }

    return ready;
}

/* Reject pending admissions and removals before the game's START writes the four-second
 * deadline. */
int rac3_room_start(void) {
    if (!rac3_room_is_host() || !staging() || !mp_net_party_ready() || !mp_custom_all_ready()) {
        return 0;
    }

    read_members();
    read_slots();
    host_frame();
    const int count = rac3_room_count();

    if (!count || stage.slot_client[0] != rac3_room_my_client()
        || count != rac3_room_ready_count()) {
        return 0;
    }

    for (int i = 0; i < room.count; i++) {
        if (!room.m[i].excluded && slot_of(room.m[i].index, 0) < 0) {
            return 0;
        }
    }

    for (int s = 0; s < stage.width; s++) {
        const int state = GREF(int16_t, at(GS_STATE, s));

        if (GREF(int16_t, at(GS_CLIENT, s)) != stage.slot_client[s]
            || (stage.slot_client[s] >= 0 && state != STATE_READY && state != STATE_JOINED)) {
            return 0;
        }
    }

    GREF(int32_t, gs() + GS_PLAYERS) = count;
    GREF(int32_t, NET_BLOCK + 0x130) = count;

    return 1;
}

/* ---- What the screens show ---- */

int rac3_room_phase(void) {
    /* No room, or no settings object yet, means no phase. */
    if (!rac3_room_active() || gs() == 0) {
        return RAC3_ROOM_NONE;
    }

    const int program = openrac_game_loaded_overlay();

    /* Any program but the lobby is a map, so the match runs. */
    if (program != MENU_PROGRAM) {
        return RAC3_ROOM_MATCH;
    }

    if (stage.results && GREF(int16_t, at(GS_STATE, 0)) >= STATE_STARTED) {
        return RAC3_ROOM_RESULTS;
    }

    return staging() ? RAC3_ROOM_STAGING : RAC3_ROOM_STARTING;
}

int rac3_room_width(void) {
    return stage.width;
}

int rac3_room_count(void) {
    int count = 0;

    /* Each slot with a client is a player in the room. */
    for (int s = 0; s < stage.width; s++) {
        count += stage.slot_client[s] >= 0;
    }

    return count;
}

int rac3_room_team_play(void) {
    return gs() != 0 && GREF(uint8_t, gs() + GS_TEAM_PLAY) != 0;
}

int rac3_room_countdown(void) {
    /* A countdown runs only between START and the map. */
    if (rac3_room_phase() != RAC3_ROOM_STARTING) {
        return -1;
    }

    const int32_t left = GREF(int32_t, gs() + GS_MATCH_START) - GREF(int32_t, NET_CLOCK);

    return left <= 0 ? 0 : (left + 999) / 1000;
}

int rac3_room_slot_client(int slot) {
    return slot >= 0 && slot < stage.width ? stage.slot_client[slot] : -1;
}

int rac3_room_slot_local(int slot) {
    return rac3_room_slot_client(slot) >= 0 ? stage.local[slot] : 0;
}

const rac3_room_player* rac3_room_player_at(int slot) {
    const player* p = player_at(slot);

    if (p && stage.slot_client[slot] == rac3_room_my_client() && p->sent > p->ack) {
        return &p->pending;
    }

    return p ? &p->p : NULL;
}

const rac3_room_player* rac3_room_player_of(int client) {
    return client >= 0 && client < stage.width && stage.players[client][0].p.present
               ? &stage.players[client][0].p
               : NULL;
}

void rac3_room_results_open(void) {
    stage.results = 0;

    /* A slot somebody played has a name there. */
    for (int s = 0; s < rac3_mp_wide_slots() && s < RAC3_ROOM_MAX; s++) {
        stage.results |= GREF(uint8_t, rac3_mp_wide_results(0, s)) != 0;
    }
}

/* ---- The game's staging helpers, from the room ---- */

int rac3_room_my_row(int n) {
    const int me_client = rac3_room_my_client();
    int row = -1;

    /* Number the filled slots in order, as the game fills its staging rows. */
    for (int s = 0; s < stage.width; s++) {
        /* Empty slots take no row. */
        if (stage.slot_client[s] < 0) {
            continue;
        }

        row++;

        /* This console's `n`-th slot gives the row. */
        if (stage.slot_client[s] == me_client && n-- == 0) {
            return row;
        }
    }

    return -1;
}

int rac3_room_row_slot(int row) {
    /* Walk the filled slots, in slot order, up to the row asked for. */
    for (int s = 0; s < stage.width; s++) {
        /* The `row`-th filled slot is the answer. */
        if (stage.slot_client[s] >= 0 && row-- == 0) {
            return s;
        }
    }

    return -1;
}

/* L39_006C4788(screen, n): the staging row of this console's n-th slot (-1 none). The game walks
 * its 8 settings slots and counts the filled ones as rows (seen in game code: func_L39_006C4788,
 * src/levels/39_multiplayer_menu/save/mp_staging_row_to_slot.c); the room does the same over its whole width. */
int mp_func_L39_006C4788(int screen, int n) {
    /* Outside a room the game's own search runs. */
    if (!rac3_room_active() || gs() == 0) {
        return mp_func_L39_006C4788__game(screen, n);
    }

    read_slots();

    return rac3_room_my_row(n);
}

/* L39_006C46F0(screen, row): the slot of a staging row (the game matches the row's name text
 * against the slots' names, so two equal names would give one slot; the room's rows are the filled
 * slots in order, as the game fills its rows, and go past the game's eight). */
int mp_func_L39_006C46F0(gaddr screen, int row) {
    /* Outside a room the game's own row match runs. */
    if (!rac3_room_active() || gs() == 0) {
        return mp_func_L39_006C46F0__game(screen, row);
    }

    read_slots();

    return rac3_room_row_slot(row);
}

/* L39_006C45C8(screen, row, &local): whether a staging row is one of this console's slots; `local`
 * gets which of them, counted from 0 (-1 when it is not). The game finds the row's slot by name
 * (seen in game code: func_L39_006C45C8, src/levels/39_multiplayer_menu/hero/mp_staging_local_player.c). */
int mp_func_L39_006C45C8(gaddr screen, int row, gaddr local_out) {
    /* Outside a room the game's own check runs. */
    if (!rac3_room_active() || gs() == 0) {
        return mp_func_L39_006C45C8__game(screen, row, local_out);
    }

    read_slots();
    const int slot = rac3_room_row_slot(row);
    const int me_client = rac3_room_my_client();

    GREF(int32_t, (gaddr)local_out) = -1;

    /* A row that is empty or another console's is not one of this console's slots. */
    if (slot < 0 || stage.slot_client[slot] != me_client) {
        return 0;
    }

    int local = 0;

    /* Count this console's slots before this one to give its local index. */
    for (int s = 0; s < slot; s++) {
        local += stage.slot_client[s] == me_client;
    }

    GREF(int32_t, (gaddr)local_out) = local;

    return 1;
}

/* L39_006D4ED8(screen, local, name, skin, team, state, clan): this console's slot `local` changed
 * (READY, a team or skin, a leave). `local` is the index among this console's own slots, 0 or 1,
 * not a settings slot. The game's host writes its settings and a joiner sends the host a slot
 * update (channel 17); the room takes both: the host's room applies it, a joiner's asks the host's
 * room (seen in game code: func_L39_006D4ED8, L39_006D4ED8.c). A state the room does not hold (a
 * leave, a kick) still goes as the game's channel 17 message, which the host's core handler
 * (func_0019A4D0) applies. Returns 1 when sent, 0 when the console has no such slot (the game's own
 * refusal). */
int mp_func_L39_006D4ED8(
    gaddr screen, int local, gaddr name, int skin, int team, int state, gaddr clan
) {
    /* Outside a room the game's own slot update runs. */
    if (!rac3_room_active() || gs() == 0) {
        return mp_func_L39_006D4ED8__game(screen, local, name, skin, team, state, clan);
    }

    read_members();
    read_slots();

    /* A slot this console does not have is left to the game, which refuses it. */
    if (slot_of(rac3_room_my_client(), local) < 0) {
        return mp_func_L39_006D4ED8__game(screen, local, name, skin, team, state, clan);
    }

    if (state != STATE_READY && state != STATE_JOINED) {
        if (rac3_room_is_host()) {
            return mp_func_L39_006D4ED8__game(screen, local, name, skin, team, state, clan);
        }

        rac3_mp_net_slot_update(local, team, skin, state, (gaddr)name, (gaddr)clan);
        return 1;
    }

    const rac3_room_player* choice = local_choice(local);

    if (!choice || !staging()) {
        return 0;
    }

    rac3_room_player edit = *choice;

    edit.team = (int16_t)team;
    edit.skin = (int16_t)skin;
    edit.ready = state == STATE_READY;
    snprintf(edit.clan, sizeof edit.clan, "%.4s", clan ? (const char*)G((gaddr)clan) : "");
    int mask = EDIT_READY;

    if (edit.team != choice->team) {
        mask |= EDIT_TEAM;
    }

    if (edit.skin != choice->skin) {
        mask |= EDIT_SKIN;
    }

    /* `name` is the memory card profile's. The room already has the account's (take_name). */
    if (strcmp(edit.clan, choice->clan)) {
        mask |= EDIT_IDENTITY;
    }

    return request_slot(local, edit, mask);
}
