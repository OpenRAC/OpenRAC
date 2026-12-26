/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The rules of mp_late.h: when a match is open, which team a newcomer gets, and the exchange of the
 * match between host and newcomer. */
#include "mp_late.h"

#include "mp_filters.h"
#include "mp_menus.h"
#include "mp_wide.h"
#include "mp_world.h"
#include "openrac/game_host.h"

/* ---- Game facts ---- */

/* The settings (seen in game code: net_handle_join_request). */
#define SETTINGS_TEAM 0xD0u
#define SETTINGS_CLIENT 0xE0u
#define SETTINGS_STATE 0xF0u
#define SETTINGS_ACCOUNT 0x150u
#define SETTINGS_MODE 0x180u
#define SETTINGS_TEAM_PLAY 0x19Du
#define STATE_IN_GAME 8

/* The match's modes (seen in game code: mp_match_update). */
enum {
    RULES_SIEGE = 0,
    RULES_CTF = 1,
    RULES_DEATHMATCH = 2
};

/* The network block (seen in game code: net_handle_join_request). */
#define NET_TIME (NET_BLOCK + 0x128u)
#define NET_MAX_PLAYERS (NET_BLOCK + 0x134u)
#define NET_MODE (NET_BLOCK + 0x5F8u)

/* The match's state (seen in game code: mp_match_update). */
#define MATCH_LIMIT 0x000u    /* The time limit in milliseconds, -1 for none. */
#define MATCH_START 0x004u    /* The net time of the start, -1 before it. */
#define MATCH_SCORE 0x018u    /* Kills and deaths, two s16 a slot. */
#define MATCH_SUICIDES 0x198u /* An s16 a slot. */
#define MATCH_OVER 0x1F0u     /* The frames since the match ended, 0 while it runs. */
#define MATCH_TEAMS 0x20Cu    /* Points at the nodes' owners. */
#define MATCH_CAPTURES 0x210u /* Points at the flag captures of each team. */
#define TEAMS_OWNERS 0xA8u
#define CAPTURES_FIRST 0x8u
#define NODES 8

/* The join request behind its class and channel (seen in game code: net_handle_join_request). */
#define REQUEST_COUNT 2u
#define REQUEST_TEAMS (2u + 0x28u)

#define TEAMS 8

/* ---- Limits ---- */

/* Nobody joins in the first seconds, while consoles of the start may still load. */
#define OPEN_AFTER_MS 3000

/* A newcomer needs some of this time to load the map, and then wants to play. */
#define CLOSE_BEFORE_END_MS 60000

/* Network updates the map gets to set its objects up before the match is put into it. */
#define SETTLE_FRAMES 15

/* The wait before a request without a full answer goes again, and before the second request. That one
 * mends what changed while the first answer was on its way. */
#define ASK_AGAIN_MS 3000
#define SNAPSHOTS 2

/* The data of one part, and the most parts: more than twice the fullest map (assumed). */
#define PART_DATA (MP_LATE_PART - MP_LATE_HEADER)
#define PARTS 32

/* A client number no console has, for a slot the game must leave alone. */
#define CLIENT_NOBODY (-2)

/* ---- State ---- */

static struct {
    int admitting; /* The game's join handler runs with the values below changed. */
    int mode;      /* The mode before that. */
    int keep_slot; /* The first slot was empty and has CLIENT_NOBODY for now. */
} door;

static struct {
    int joined;      /* This console joined a match that already ran. */
    int frames;      /* The network updates since its map runs. */
    int snapshots;   /* The matches it has received in full. */
    uint32_t number; /* The request now waiting for its answer. */
    int64_t ask_ms;  /* When to ask next. */
    uint32_t parts;  /* The parts here, a bit each. */
    size_t length;   /* The match's bytes, known once its last part is here. */
    uint8_t data[PARTS * PART_DATA];
} late;

/* Returns the settings in the game's memory, 0 outside a room. */
static gaddr settings(void) {
    return GREF(gaddr, RAC3_MADDR(0x00241640u));
}

/* Returns the s16 of settings slot `slot` in the array at `offset`. */
static int16_t* slot_value(uint32_t offset, int slot) {
    return &GREF(int16_t, rac3_mp_wide_settings(offset, slot));
}

/* ---- The host's door ---- */

int mp_late_open(void) {
    const gaddr gs = settings();
    const gaddr match = rac3_mp_wide_mode();

    /* The match must run here, with everything this console could tell a newcomer. */
    if (room.host != srv.session || !gs || !match || !dme.playing || mp_late_waiting()
        || GREF(int16_t, gs + SETTINGS_STATE) != STATE_IN_GAME) {
        return 0;
    }

    /* The host's own choice, and a match that is over takes nobody. */
    if (!mp_filter_choice(1, MP_FILTER_LATE) || GREF(int32_t, match + MATCH_OVER) != 0) {
        return 0;
    }

    const int32_t start = GREF(int32_t, match + MATCH_START);
    const int32_t limit = GREF(int32_t, match + MATCH_LIMIT);
    const int32_t played = GREF(int32_t, NET_TIME) - start;

    return start != -1 && played >= OPEN_AFTER_MS
           && (limit == -1 || played < limit - CLOSE_BEFORE_END_MS);
}

/* Returns how `team` does in the match, higher for better. */
static int team_score(int team) {
    const gaddr match = rac3_mp_wide_mode();
    const int mode = GREF(int32_t, settings() + SETTINGS_MODE);
    int score = 0;

    /* The captures count in a flag match. */
    if (mode == RULES_CTF) {
        const gaddr captures = GREF(gaddr, match + MATCH_CAPTURES);

        return captures && team < 2 ? GREF(int32_t, captures + CAPTURES_FIRST + 4u * team) : 0;
    }

    /* In Siege the team with fewer nodes is behind. */
    if (mode == RULES_SIEGE) {
        const gaddr teams = GREF(gaddr, match + MATCH_TEAMS);

        /* In Siege the nodes a team holds are its score. */
        for (unsigned node = 0; teams && node < NODES; node++) {
            score += GREF(int32_t, teams + TEAMS_OWNERS + 4u * node) == team;
        }

        return score;
    }

    /* A deathmatch adds up its players' kills, less their suicides. */
    for (int slot = 0; slot < GAME_CLIENTS; slot++) {
        int16_t kills[2] = {0}, suicides = 0;

        /* Only the players of this team count. */
        if (*slot_value(SETTINGS_CLIENT, slot) < 0 || *slot_value(SETTINGS_TEAM, slot) != team) {
            continue;
        }

        rac3_mp_wide_mode_copy(MATCH_SCORE, slot, 1, (uint8_t*)kills, 1);
        rac3_mp_wide_mode_copy(MATCH_SUICIDES, slot, 1, (uint8_t*)&suicides, 1);
        score += kills[0] - suicides;
    }

    return score;
}

/* Returns the team a newcomer who asked for `wanted` plays in: the one with fewer players, then the
 * one that is behind, then the wanted one. */
static int pick_team(int wanted) {
    const gaddr gs = settings();
    int players[TEAMS] = {0};
    int teams = 0;

    /* Count the players of each team. */
    for (int slot = 0; slot < GAME_CLIENTS; slot++) {
        const int team = *slot_value(SETTINGS_TEAM, slot);

        /* A team with a player in it is one that plays. */
        if (*slot_value(SETTINGS_CLIENT, slot) >= 0 && team >= 0 && team < TEAMS) {
            teams += players[team]++ == 0;
        }
    }

    /* A deathmatch has the teams its players chose, the other modes and a lone team two. */
    const int fixed = GREF(int32_t, gs + SETTINGS_MODE) != RULES_DEATHMATCH || teams < 2;
    int best = -1;

    /* Compare the teams that are in the match. */
    for (int team = 0; team < TEAMS; team++) {
        /* A mode with two teams has no others, and in Deathmatch an empty team is none to join. */
        if (fixed ? team > 1 : players[team] == 0) {
            continue;
        }

        const int less = best < 0 ? -1 : players[team] - players[best];
        const int behind = best < 0 ? 0 : team_score(team) - team_score(best);

        /* The team with fewer players comes first, then the one that is behind, then the one
         * asked for. */
        if (less < 0 || (less == 0 && (behind < 0 || (behind == 0 && team == wanted)))) {
            best = team;
        }
    }

    return best;
}

/* Returns how many settings slots are free. */
static int free_slots(void) {
    int count = 0;

    /* A free slot has no client. */
    for (int slot = 0; slot < GAME_CLIENTS && slot < GREF(int32_t, NET_MAX_PLAYERS); slot++) {
        count += *slot_value(SETTINGS_CLIENT, slot) == -1;
    }

    return count;
}

int mp_late_begin(uint8_t* message, size_t length, int client) {
    const gaddr gs = settings();
    const int seats = length > REQUEST_TEAMS + 4 ? get32(message + REQUEST_COUNT) : 0;
    const int empty = gs ? free_slots() : 0;

    /* The match may have ended or filled up while the request was on its way. */
    if (door.admitting || !mp_late_open() || seats < 1 || seats > 2 || seats > empty) {
        return 0;
    }

    const int team = pick_team(message[REQUEST_TEAMS]);

    /* All players of one console join the same team. */
    for (int seat = 0; seat < seats && team >= 0; seat++) {
        put16(message + REQUEST_TEAMS + 2 * seat, (int16_t)team);
    }

    /* The game refuses an account that has a slot, also in a slot that is free again. */
    for (int slot = 0; slot < GAME_CLIENTS; slot++) {
        /* Only a free slot forgets its account. */
        if (*slot_value(SETTINGS_CLIENT, slot) == -1) {
            GREF(int32_t, rac3_mp_wide_settings(SETTINGS_ACCOUNT, slot)) = -1;
        }
    }

    /* The state of the first slot is also the state of the match, so a newcomer sits elsewhere if
     * there is another place. */
    door.keep_slot = empty > seats && *slot_value(SETTINGS_CLIENT, 0) == -1;

    /* The game takes the first free slot, so the kept one is made to look used. */
    if (door.keep_slot) {
        *slot_value(SETTINGS_CLIENT, 0) = CLIENT_NOBODY;
    }

    /* The handler refuses everybody in a started match, and counts the second team wrong when it
     * checks the teams' sizes (seen in game code: net_handle_join_request). */
    door.admitting = 1;
    door.mode = GREF(int32_t, NET_MODE);
    GREF(int32_t, NET_MODE) = RULES_SIEGE;
    GREF(int16_t, gs + SETTINGS_STATE) = 0;

    rac3_mp_log("[info] rac3: late join client=%d seats=%d team=%d\n", client, seats, team);

    return 1;
}

void mp_late_end(void) {
    /* Both the settings and the caller of mp_late_begin end it. */
    if (!door.admitting) {
        return;
    }

    door.admitting = 0;
    GREF(int32_t, NET_MODE) = door.mode;
    GREF(int16_t, settings() + SETTINGS_STATE) = STATE_IN_GAME;

    /* The slot is free again. */
    if (door.keep_slot) {
        *slot_value(SETTINGS_CLIENT, 0) = -1;
    }
}

/* ---- Late players on every console ---- */

int mp_late_loading(int slot, const member* m) {
    /* This console joined late itself, and does not know who else did. Who plays is in state 8. */
    const int state = *slot_value(SETTINGS_STATE, slot);

    /* The state of the first slot is also that of the match, and this console may hold its start. */
    const int held = slot == 0 && dme.held_start;

    return m->late ? state != STATE_IN_GAME || slot == 0
                   : late.joined && state != STATE_IN_GAME && !held;
}

void mp_late_arrived(int slot, member* m) {
    /* Every array of the match with a value a slot, and its bytes (mp_wide.c). */
    static const uint32_t scores[] = {0x18, 0x198, 0x38, 0x40, 0x48, 0x50, 0x58, 0x78};
    uint8_t none[0x24] = {0};

    m->late = 0;

    /* The slot can still hold the score of somebody who left. */
    for (size_t i = 0; dme.playing && i < sizeof scores / sizeof scores[0]; i++) {
        rac3_mp_wide_mode_copy(scores[i], slot, 1, none, 0);
    }

    /* From now on this player can take over the match too. */
    mp_net_party_successors();
}

/* ---- The newcomer ---- */

void mp_late_settings(int started) {
    late.joined = started;
    late.frames = late.snapshots = 0;
    late.parts = 0;
    late.ask_ms = 0;
}

int mp_late_outside(void) {
    return late.joined && openrac_game_loaded_overlay() == MENU_PROGRAM;
}

int mp_late_waiting(void) {
    return late.joined && late.snapshots == 0;
}

/* Asks the host for the match. */
static void ask(int64_t now) {
    uint8_t number[4];

    late.parts = 0;
    late.length = 0;
    late.ask_ms = now + ASK_AGAIN_MS;
    put32(number, (int32_t)++late.number);
    rac3_mp_net_room_send(room.host, RELAY_WORLD_REQUEST, number, sizeof number);
}

void mp_late_frame(void) {
    /* Only a late player on its map has anything to do. */
    if (!late.joined || !dme.playing) {
        return;
    }

    /* The host left and everybody else with it: this console's match is the match now. */
    if (room.host == srv.session) {
        late.snapshots = SNAPSHOTS;
    }

    /* Until the match is known the world stands. */
    if (mp_late_waiting()) {
        mp_world_hold();
    }

    /* The map's objects set themselves up in their first updates. */
    if (++late.frames < SETTLE_FRAMES) {
        return;
    }

    mp_world_settle();

    const int64_t now = mp_net_host_ms();

    /* An answer can get lost, so it is asked for again, a few times. */
    if (late.snapshots < SNAPSHOTS && now >= late.ask_ms) {
        ask(now);
    }
}

void mp_late_receive(const uint8_t* part, size_t length) {
    const int index = part[4], count = part[5];
    const size_t bytes = length - MP_LATE_HEADER;
    const int last = index == count - 1;

    /* An answer to an earlier request, or one too long. Only the last part may be short. */
    if (!late.joined || (uint32_t)get32(part) != late.number || count > PARTS
        || late.snapshots >= SNAPSHOTS || (!last && bytes != PART_DATA)) {
        return;
    }

    memcpy(late.data + (size_t)index * PART_DATA, part + MP_LATE_HEADER, bytes);
    late.parts |= UINT32_C(1) << index;

    /* The last part tells how long the whole is. */
    if (last) {
        late.length = (size_t)index * PART_DATA + bytes;
    }

    const uint32_t all = count == PARTS ? UINT32_MAX : (UINT32_C(1) << count) - 1;

    /* The parts come in order over TCP, but one of an earlier host may be missing. */
    if (late.parts != all) {
        return;
    }

    mp_world_apply(late.data, late.length);
    late.snapshots++;
    late.number++;
    late.ask_ms = mp_net_host_ms() + ASK_AGAIN_MS;
    rac3_mp_log(
        "[info] rac3: late join has the match, bytes=%zu snapshot=%d\n", late.length, late.snapshots
    );
}

/* ---- The host's answer ---- */

void mp_late_request(int32_t from, const uint8_t* number) {
    static uint8_t match[PARTS * PART_DATA];
    const size_t length =
        dme.playing && !mp_late_waiting() ? mp_world_write(match, sizeof match) : 0;
    const int count = (int)((length + PART_DATA - 1) / PART_DATA);

    /* The newcomer asks again when nothing comes. */
    for (int i = 0; i < count; i++) {
        uint8_t part[MP_LATE_PART];
        const size_t at = (size_t)i * PART_DATA;
        const size_t bytes = length - at < PART_DATA ? length - at : PART_DATA;

        memcpy(part, number, 4);
        part[4] = (uint8_t)i;
        part[5] = (uint8_t)count;
        memcpy(part + MP_LATE_HEADER, match + at, bytes);
        rac3_mp_net_room_send(from, RELAY_WORLD, part, (int)(MP_LATE_HEADER + bytes));
    }

    rac3_mp_log("[info] rac3: sent the match to session=%d bytes=%zu\n", from, length);
}

void mp_late_reset(void) {
    memset(&door, 0, sizeof door);
    mp_world_reset();

    /* The next match in this room starts for everybody at once. */
    if (!room.started) {
        mp_late_settings(0);
    }
}
