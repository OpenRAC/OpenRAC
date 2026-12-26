/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the online front end shows on a real server: the players, servers, games, rooms, talk and
 * results, gathered once a frame from the online play (mp_net_internal.h), the room (mp_room.h),
 * the launcher's profile (openrac/social.h) and the lobby's own memory. Nothing here asks the
 * server for anything; mp_front_drive.c does. */
#include <ctype.h>

#include "mp_admin.h"
#include "mp_card.h"
#include "mp_connection.h"
#include "mp_custom_map.h"
#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_local.h"
#include "mp_front_parts.h"
#include "mp_map_store.h"
#include "mp_match.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_rooms.h"
#include "mp_rules.h"
#include "mp_servers.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/social.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))

/* ---- The lobby's memory (level 39 and the executable, PAL's addresses) ---- */

/* The match's results (the page func_L39_006A83B8 fills reads them): per slot unless said. */
#define RESULTS RAC3_MADDR(0x001FD7E8u)
#define RESULTS_TEAM_OF 0x120u
#define RESULTS_COMBAT 0x140u
#define RESULTS_NODES 0x160u /* Siege's own count */
#define RESULTS_CAPTURES 0x170u
#define RESULTS_RETURNS 0x178u
#define RESULTS_WINNER 0x1A8u /* the team, or the slot when nobody played in teams; -1 a draw */
#define RESULTS_SUICIDES_OF 0x1B8u
#define RESULTS_MODE 0x80Cu
#define RESULTS_IN_TEAMS 0x828u

/* tNW_GameSettings: the level and the mode of the room's game. */
#define SETTINGS_LEVEL 0x17Cu
#define SETTINGS_MODE 0x180u

/* A listing as func_L39_006CC360 packs it and func_L39_006CC458 reads it. */
#define LISTING_BYTES 0x18Cu
#define LISTING_MOST 0x164u
#define LISTING_LEAST 0x168u
#define LISTING_LEVEL 0x16Cu
#define LISTING_SKILL 0x170u
#define LISTING_RULES 0x174u
#define LISTING_FIELD1 0x178u

/* The options of a listing this file reads. */
enum {
    LISTED_WEAPON = 4, /* the first of eight: 1 is not available */
    LISTED_TIME = 0xF, /* in fives of minutes */
    LISTED_NO_VEHICLES = 0x13,
    LISTED_BOOTS = 0x1A,
    LISTED_ARMED = 0x1B,
    LISTED_AMMO = 0x1C,
};

/* The game's texts. */
#define TEXT_DRAW 0x0F3A
#define WEAPON_TEXTS RAC3_MADDR(0x00248450u) /* the eight weapons' names (screen 40) */

#define TEXT_BYTES 256u

/* ---- Text ---- */

void rac3_front_copy(char* out, size_t size, const char* text) {
    size_t length = strlen(text);

    if (length >= size) {
        length = size - 1;

        /* A letter of several bytes is left out whole. */
        while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80) {
            length--;
        }
    }

    memmove(out, text, length);
    out[length] = 0;
}

/* Copies a player's name of at most `length` of the game's bytes in UTF-8. */
static void copy_player(char* out, size_t size, const char* name, size_t length) {
    mp_text_utf8(out, size, name, length, rac3_front_letters());
    mp_text_label(out, size, out[0] != 0 ? out : "Player");
}

/* Copies the game's text at `text` in UTF-8 (func_L39_005958A0), without its colour marks. */
static void copy_guest(char* out, size_t size, gaddr text) {
    static gaddr buffer;

    out[0] = 0;

    if (text == 0 || text >= GUEST_RAM_SIZE) {
        return;
    }

    if (buffer == 0) {
        buffer = openrac_guest_static(3 * TEXT_BYTES);
    }

    mp_func_L39_005958A0((int)buffer, (int)text, TEXT_BYTES - 1);

    char* read = (char*)G(buffer);
    char* write = read;

    for (; *read != 0; read++) {
        if ((unsigned char)*read >= 0x20) {
            *write++ = *read;
        } else if (*read == 1) {
            *write++ = ' ';
        }
    }

    *write = 0;
    rac3_front_copy(out, size, (const char*)G(buffer));
}

void rac3_front_text(char* out, size_t size, int id) {
    copy_guest(out, size, (gaddr)mp_func_L39_0059A970(id));
}

const char* rac3_front_map_name(int map) {
    static const int TEXTS[FRONT_MAPS] =
        {0xBB1, 0xBB2, 0xDA, 0xBB4, 0xD8, 0xD4, 0x18C4, 0x18C5, 0x18C6, 0x18C7};
    static char name[32];

    name[0] = 0;

    if (map >= 0 && map < FRONT_MAPS) {
        rac3_front_text(name, sizeof name, TEXTS[map]);
    }

    return name;
}

void rac3_front_write_map_name(char* out, size_t size, int map, int custom) {
    const mp_custom_map* own = mp_custom_by_number(custom);

    rac3_front_copy(out, size, own != NULL ? own->name : rac3_front_map_name(map));
}

const char* rac3_front_mode_name(int mode, int teams) {
    static const int TEXTS[FRONT_MODES] = {0x1024, 0x10E2, 0x1026};
    static char name[40];
    char text[32] = "";

    if (mode >= 0 && mode < FRONT_MODES) {
        rac3_front_text(text, sizeof text, TEXTS[mode]);
    }

    /* Deathmatch alone can be played either way. */
    openrac_say_with(
        name,
        sizeof name,
        mode == FRONT_DEATHMATCH && teams ? "modes|Team {0}" : "{0}",
        (const char* const[]){text, NULL}
    );

    return name;
}

/* Writes how long before `now` (Unix seconds) `then` was, "" when either is not known. */
static void ago(char* out, size_t size, uint64_t now, uint64_t then) {
    static const struct {
        uint64_t seconds;
        const char *one, *many;
    } UNITS[] = {
        {604800, "{0} week ago", "{0} weeks ago"},
        {86400, "{0} day ago", "{0} days ago"},
        {3600, "{0} hour ago", "{0} hours ago"},
        {60, "{0} minute ago", "{0} minutes ago"},
    };

    out[0] = 0;

    if (then == 0 || now == 0) {
        return;
    }

    const uint64_t since = now > then ? now - then : 0;

    for (int n = 0; n < COUNT(UNITS); n++) {
        const uint64_t count = since / UNITS[n].seconds;

        if (count > 0) {
            openrac_say_count(out, size, (int)count, UNITS[n].one, UNITS[n].many, NULL);
            return;
        }
    }

    rac3_front_copy(out, size, openrac_say("Just now"));
}

/* ---- The players by name ---- */

#define PLAYERS_MOST 512
/* The kinds of key: a player key's hash, an account and a session never meet. */
#define KEY_HEX (1ull << 63)
#define KEY_ACCOUNT (1ull << 62)
#define KEY_SESSION (1ull << 61)
/* The second player on a console has the first one's names. */
#define KEY_SEAT (1ull << 60)

static uint64_t g_keys[PLAYERS_MOST];
static front_player g_players[PLAYERS_MOST];
static int g_next_player;

/* Returns the FNV-1a hash of `text`. */
static uint64_t text_hash(const char* text) {
    uint64_t hash = 0xCBF29CE484222325ull;

    for (; *text != 0; text++) {
        hash = (hash ^ (unsigned char)*text) * 0x100000001B3ull;
    }

    return hash;
}

const front_player* rac3_front_player(uint64_t key) {
    for (int n = 0; key != 0 && n < PLAYERS_MOST; n++) {
        if (g_keys[n] == key) {
            return &g_players[n];
        }
    }

    return NULL;
}

/* Keeps a player's names and returns the key the front end has for them, 0 for nobody. */
static uint64_t remember(
    const char* hex, uint64_t account, int32_t session, const char* name, int seat
) {
    uint64_t key = hex[0] != 0    ? (text_hash(hex) >> 4) | KEY_HEX
                   : account != 0 ? account | KEY_ACCOUNT
                   : session != 0 ? (uint32_t)session | KEY_SESSION
                                  : 0;

    if (key == 0) {
        return 0;
    }

    key |= seat ? KEY_SEAT : 0;

    front_player* player = (front_player*)rac3_front_player(key);

    if (player == NULL) {
        g_keys[g_next_player] = key;
        player = &g_players[g_next_player];
        g_next_player = (g_next_player + 1) % PLAYERS_MOST;
        memset(player, 0, sizeof *player);
        player->key = key;
    }

    /* The lists know different names of one player: none is forgotten. */
    player->session = session != 0 ? session : player->session;
    player->account = account != 0 ? account : player->account;
    rac3_front_copy(player->hex, sizeof player->hex, hex);
    rac3_front_copy(player->name, sizeof player->name, name);

    return key;
}

/* ---- Who is on the server ---- */

/* A player this console sees now: in its room, or told of by the server. */
typedef struct {
    int32_t session;
    uint64_t account;
    const char* hex;
    const struct openrac_chat_member* member; /* NULL for one elsewhere */
    const mp_peer* peer;                      /* NULL for one the server's list has not */
} live_player;

static live_player g_live[128];
static int g_live_count;
static const openrac_social_profile* g_profile; /* NULL without the launcher */

static void gather_live(void) {
    int peers, more;
    const mp_peer* peer = mp_peers(&peers, &more);

    g_live_count = 0;

    for (int n = 0; n < openrac_online.count && g_live_count < COUNT(g_live); n++) {
        const struct openrac_chat_member* member = &openrac_online.members[n];

        g_live[g_live_count++] = (live_player){member->session,
                                               member->account,
                                               openrac_social_key(member->session),
                                               member,
                                               NULL};
    }

    for (int n = 0; n < peers && g_live_count < COUNT(g_live); n++) {
        live_player* known = NULL;

        for (int k = 0; k < g_live_count; k++) {
            known = g_live[k].session == peer[n].session ? &g_live[k] : known;
        }

        if (known != NULL) {
            known->peer = &peer[n];
        } else {
            g_live[g_live_count++] =
                (live_player){peer[n].session, peer[n].account, peer[n].key, NULL, &peer[n]};
        }
    }
}

static const live_player* live_by_key(const char* hex) {
    for (int n = 0; hex[0] != 0 && n < g_live_count; n++) {
        if (strcmp(g_live[n].hex, hex) == 0) {
            return &g_live[n];
        }
    }

    return NULL;
}

static const live_player* live_by_session(int32_t session) {
    for (int n = 0; session != 0 && n < g_live_count; n++) {
        if (g_live[n].session == session) {
            return &g_live[n];
        }
    }

    return NULL;
}

static const openrac_social_friend* friend_by_key(const char* hex) {
    for (int n = 0; g_profile != NULL && hex[0] != 0 && n < g_profile->friend_count; n++) {
        if (strcmp(g_profile->friends[n].player.key, hex) == 0) {
            return &g_profile->friends[n];
        }
    }

    return NULL;
}

/* Returns whether `hex` is among the `count` people of `list`. */
static int listed_person(const openrac_social_person* list, int count, const char* hex) {
    for (int n = 0; hex[0] != 0 && n < count; n++) {
        if (strcmp(list[n].key, hex) == 0) {
            return 1;
        }
    }

    return 0;
}

/* Returns the listed game with `code`, NULL for none. */
static const listed_game* game_by_code(const char* code) {
    for (int n = 0; code[0] != 0 && n < lobby.games_count; n++) {
        if (strcmp(lobby.games[n].code, code) == 0) {
            return &lobby.games[n];
        }
    }

    return NULL;
}

static void describe_game(char* out, size_t size, const listed_game* game) {
    char map[32];

    rac3_front_write_map_name(
        map, sizeof map, (int)(game->ad.field3 >> 3 & 31) - 1, game->policy.custom
    );
    snprintf(out, size, "%s, %s", map, rac3_front_mode_name(game->ad.field3 >> 11 & 3, 0));
}

/* ---- A person ---- */

/* Copies a name, without marks that do not print. One with nothing left to read is a "?". */
static void copy_name(char* out, size_t size, const char* name) {
    size_t length = 0;
    int seen = 0;

    rac3_front_copy(out, size, name);

    for (const char* from = out; *from != 0; from++) {
        if ((unsigned char)*from >= 0x20 && *from != 0x7F) {
            seen |= *from != ' ';
            out[length++] = *from;
        }
    }

    out[length] = 0;

    if (length > 0 && !seen) {
        rac3_front_copy(out, size, "?");
    }
}

/* Splits "Skrunch #7F3A" into the name and the tag. */
static void name_person(openrac_front_person* person, const char* name, const char* tag) {
    char bare[sizeof person->name];
    const size_t length = strlen(name);

    if (length > 6 && name[length - 6] == ' ' && name[length - 5] == '#'
        && length - 6 < sizeof bare) {
        snprintf(bare, sizeof bare, "%.*s", (int)(length - 6), name);
        tag = name + length - 4;
        name = bare;
    }

    copy_name(person->name, sizeof person->name, name);
    rac3_front_copy(person->tag, sizeof person->tag, tag);
}

static void card_person(openrac_front_person* person, const struct openrac_player_card* card) {
    static const char* const PLATFORMS[] = {"Windows", "Linux", "macOS", "Android"};

    person->platform = card->visibility == 2 ? card->platform
                       : card->visibility    ? OPENRAC_FRONT_HIDDEN_CARD
                                             : OPENRAC_FRONT_NO_CARD;

    if (card->visibility == 2) {
        const int known = card->platform >= 0 && card->platform < COUNT(PLATFORMS);

        person->input = card->input;
        rac3_front_copy(
            person->platform_name,
            sizeof person->platform_name,
            known ? PLATFORMS[card->platform] : card->other
        );
        snprintf(
            person->version,
            sizeof person->version,
            card->build[0] != 0 ? "%.12s (%.7s%s)" : "%.12s%.0s%s",
            card->version,
            card->build,
            card->official        ? ""
            : card->build[0] != 0 ? openrac_say(", custom")
                                  : openrac_say(" (custom)")
        );
    }
}

/* The badge of a role the server gave. */
static uint32_t staff_flags(int role) {
    return (mp_admin_manages(role) ? OPENRAC_FRONT_ADMIN : 0u)
           | (role == MP_OWNER ? OPENRAC_FRONT_HEAD_ADMIN : 0u)
           | (role == MP_MODERATOR ? OPENRAC_FRONT_MODERATOR : 0u);
}

/* The flags every list shows of the player with these names. */
static uint32_t common_flags(const char* hex, uint64_t account, int32_t session) {
    uint32_t flags = 0;

    if (session != 0 && session == srv.session) {
        return OPENRAC_FRONT_SELF | OPENRAC_FRONT_ONLINE_NOW | staff_flags(mp_admin_self());
    }

    if (friend_by_key(hex) != NULL || (account != 0 && mp_room_friend(account))) {
        flags |= OPENRAC_FRONT_IS_FRIEND;
    }

    if ((hex[0] != 0 && openrac_social_blocked(hex))
        || (session != 0 && mp_filters_blocked(session))) {
        flags |= OPENRAC_FRONT_BLOCKED;
    }

    if (session != 0) {
        flags |= OPENRAC_FRONT_ONLINE_NOW | staff_flags(mp_admin_role(session));
        flags |= hex[0] == 0 && account == 0 ? OPENRAC_FRONT_GUEST : 0u;
    }

    if (g_profile != NULL && listed_person(g_profile->outgoing, g_profile->outgoing_count, hex)) {
        flags |= OPENRAC_FRONT_INVITED;
    }

    for (int n = 0; g_profile != NULL && hex[0] != 0 && n < g_profile->inbox_count; n++) {
        const openrac_social_note* note = &g_profile->inbox[n];

        if (note->kind == OPENRAC_SOCIAL_FRIEND && strcmp(note->from.key, hex) == 0) {
            flags |= OPENRAC_FRONT_REQUESTED;
        }
    }

    return flags;
}

/* Returns what this player may do to `session`, as the front end's powers. */
static uint32_t person_powers(int32_t session) {
    static const struct {
        int operation;
        uint32_t power;
    } POWERS[] = {
        {MP_KICK, OPENRAC_FRONT_POWER_KICK},
        {MP_MUTE_CHAT, OPENRAC_FRONT_POWER_MUTE_CHAT},
        {MP_MUTE_VOICE, OPENRAC_FRONT_POWER_MUTE_VOICE},
        {MP_BAN_KEY, OPENRAC_FRONT_POWER_BAN},
        {MP_TEAM, OPENRAC_FRONT_POWER_TEAM},
        {MP_RENAME, OPENRAC_FRONT_POWER_RENAME},
    };

    const unsigned allowed = session != 0 ? mp_admin_powers(session) : 0;
    uint32_t powers = 0;

    for (int n = 0; n < COUNT(POWERS); n++) {
        powers |= allowed & 1u << POWERS[n].operation ? POWERS[n].power : 0u;
    }

    return powers;
}

/* Fills what is the same in every list: the names, the card, the flags and the games together. */
static void fill_person(
    openrac_front_person* person,
    const char* hex,
    uint64_t account,
    int32_t session,
    const char* name,
    const char* tag
) {
    const live_player* live = session != 0 ? live_by_session(session) : live_by_key(hex);

    memset(person, 0, sizeof *person);
    person->slot = person->team = person->ping = person->games = person->wins = -1;
    person->platform = OPENRAC_FRONT_NO_CARD;
    person->volume = 100;

    if (live != NULL) {
        session = live->session;
        account = account != 0 ? account : live->account;
        hex = hex[0] != 0 ? hex : live->hex;
    }

    name_person(person, name, tag);
    person->session = session;
    person->key = remember(hex, account, session, person->name, 0);
    person->flags = common_flags(hex, account, session);
    person->powers = person->flags & OPENRAC_FRONT_SELF ? 0 : person_powers(session);

    if (live != NULL && live->member != NULL) {
        const struct openrac_chat_member* member = live->member;

        card_person(person, &member->card);
        person->ping = member->ping_ms_plus_one - 1;
        person->flags |= member->speaking ? OPENRAC_FRONT_TALKING : 0u;
        person->flags |= member->voice == 2 ? OPENRAC_FRONT_CAN_TALK : 0u;
        person->flags |=
            openrac_online.voice.mode && member->voice != 2 ? OPENRAC_FRONT_NO_VOICE : 0u;
        person->flags |= member->muted ? OPENRAC_FRONT_MUTED_CHAT : 0u;
        person->flags |= member->ping_muted & 1 ? OPENRAC_FRONT_MUTED_PINGS : 0u;

        if (openrac_online.voice_mute != NULL && member->voice == 2
            && openrac_online.voice_mute(member, 0)) {
            person->flags |= OPENRAC_FRONT_MUTED_VOICE;
        }
    }

    if (live != NULL && live->peer != NULL && live->peer->game[0] != 0) {
        const listed_game* game = game_by_code(live->peer->game);

        rac3_front_copy(person->where, sizeof person->where, openrac_say("In a game"));

        if (game != NULL) {
            describe_game(person->where, sizeof person->where, game);
            person->flags |= mp_filter_joinable(game->world) ? OPENRAC_FRONT_JOINABLE : 0u;
        }
    } else if (session != 0) {
        rac3_front_copy(
            person->where, sizeof person->where, openrac_say(room.in ? "In this game" : "Lobby")
        );
    }

    const openrac_social_voice* voice = hex[0] != 0 ? openrac_social_settings(hex) : NULL;

    if (voice != NULL) {
        person->volume = voice->volume;
        person->flags |= voice->muted ? OPENRAC_FRONT_MUTED_VOICE : 0u;
    }

    for (int n = 0; g_profile != NULL && hex[0] != 0 && n < g_profile->player_count; n++) {
        const openrac_social_history* history = &g_profile->players[n];

        if (strcmp(history->key, hex) == 0) {
            person->games = (int)history->games;
            person->wins = (int)history->wins;
            rac3_front_copy(person->last_map, sizeof person->last_map, openrac_say(history->map));
        }
    }

    if (g_profile != NULL && g_profile->clan.name[0] != 0
        && listed_person(g_profile->clan.members, g_profile->clan.member_count, hex)) {
        rac3_front_copy(person->clan, sizeof person->clan, g_profile->clan.tag);
    }
}

/* Fills whether a friend is online, what they do and since when they are away. */
static void fill_presence(openrac_front_person* person, const openrac_social_friend* friend) {
    person->flags |= friend->online ? OPENRAC_FRONT_ONLINE_NOW : 0u;

    if (friend->online && friend->presence[0] != 0) {
        rac3_front_copy(person->where, sizeof person->where, friend->presence);
    } else if (friend->online && person->where[0] == 0) {
        rac3_front_copy(person->where, sizeof person->where, openrac_say("Online"));
    }

    ago(person->seen, sizeof person->seen, g_profile->now, friend->seen);
}

/* ---- The profile's lists ---- */

static openrac_front_person g_friends[64], g_recent[32], g_blocked[64], g_clan[32];

static void fill_friends(openrac_front_state* state) {
    int count = 0;

    /* Those who ask come first, then the friends, then those who were asked. */
    for (int n = 0; n < g_profile->inbox_count && count < COUNT(g_friends); n++) {
        const openrac_social_note* note = &g_profile->inbox[n];

        if (note->kind == OPENRAC_SOCIAL_FRIEND) {
            fill_person(&g_friends[count++], note->from.key, 0, 0, note->from.name, note->from.tag);
        }
    }

    for (int n = 0; n < g_profile->friend_count && count < COUNT(g_friends); n++) {
        const openrac_social_friend* friend = &g_profile->friends[n];
        openrac_front_person* person = &g_friends[count++];

        fill_person(person, friend->player.key, 0, 0, friend->player.name, friend->player.tag);
        person->flags |= OPENRAC_FRONT_IS_FRIEND;
        person->flags |= friend->online && friend->joinable ? OPENRAC_FRONT_JOINABLE : 0u;

        if (person->platform == OPENRAC_FRONT_NO_CARD && friend->platform >= 0) {
            const struct openrac_player_card card = {
                .visibility = 2, .platform = friend->platform, .input = friend->input, .official = 1
            };
            card_person(person, &card);
        }

        fill_presence(person, friend);
    }

    for (int n = 0; n < g_profile->outgoing_count && count < COUNT(g_friends); n++) {
        const openrac_social_person* asked = &g_profile->outgoing[n];

        fill_person(&g_friends[count], asked->key, 0, 0, asked->name, asked->tag);
        g_friends[count++].flags |= OPENRAC_FRONT_INVITED;
    }

    state->friends = g_friends;
    state->friend_count = count;
}

static void fill_profile(openrac_front_state* state) {
    const openrac_social_clan* clan = &g_profile->clan;

    state->social = 1;
    fill_friends(state);

    for (int n = 0; n < g_profile->player_count && n < COUNT(g_recent); n++) {
        const openrac_social_history* history = &g_profile->players[n];

        fill_person(&g_recent[n], history->key, 0, 0, history->name, "");
        ago(g_recent[n].seen, sizeof g_recent[n].seen, g_profile->now, history->played);
        state->recent_count = n + 1;
    }

    for (int n = 0; n < g_profile->block_count && n < COUNT(g_blocked); n++) {
        const openrac_social_person* blocked = &g_profile->blocks[n];

        fill_person(&g_blocked[n], blocked->key, 0, 0, blocked->name, blocked->tag);
        g_blocked[n].flags |= OPENRAC_FRONT_BLOCKED;
        state->blocked_count = n + 1;
    }

    for (int n = 0; clan->name[0] != 0 && n < clan->member_count + clan->invited_count; n++) {
        const int asked = n >= clan->member_count;

        const openrac_social_person* member =
            asked ? &clan->invited[n - clan->member_count] : &clan->members[n];
        const openrac_social_friend* friend = friend_by_key(member->key);

        fill_person(&g_clan[n], member->key, 0, 0, member->name, member->tag);
        g_clan[n].flags |= strcmp(member->key, clan->leader) == 0 ? OPENRAC_FRONT_LEADER : 0u;
        /* In this list the flag tells who was asked into the clan, not of a friend request. */
        g_clan[n].flags &= ~(uint32_t)OPENRAC_FRONT_INVITED;
        g_clan[n].flags |= asked ? OPENRAC_FRONT_INVITED : 0u;
        g_clan[n].flags |= strcmp(member->key, g_profile->key) == 0
                               ? OPENRAC_FRONT_SELF | OPENRAC_FRONT_ONLINE_NOW
                               : 0u;

        if (friend != NULL) {
            fill_presence(&g_clan[n], friend);
        }

        state->clan_count = n + 1;
    }

    state->recent = g_recent;
    state->blocked = g_blocked;
    state->clan = g_clan;
    state->clan_leader = clan->name[0] != 0 && strcmp(clan->leader, g_profile->key) == 0;
    rac3_front_copy(state->clan_name, sizeof state->clan_name, clan->name);
    rac3_front_copy(state->clan_tag, sizeof state->clan_tag, clan->tag);
    rac3_front_copy(state->clan_message, sizeof state->clan_message, clan->message);
}

/* ---- The servers ---- */

static openrac_front_server g_servers[NET_CITIES];

/* Returns whether `address` is one of a profile's servers, with or without its port. */
static int listed_address(
    const char (*list)[261], int count, const char* address, const char* host
) {
    for (int n = 0; n < count; n++) {
        if (strcmp(list[n], address) == 0 || strcmp(list[n], host) == 0) {
            return 1;
        }
    }

    return 0;
}

static void fill_servers(openrac_front_state* state) {
    static const char* const MODES[] = {"Siege", "CTF", "Deathmatch"};
    int count;
    const mp_server_row* rows = mp_servers(&count);

    for (int n = 0; n < count && n < COUNT(g_servers); n++) {
        const mp_server_row* row = &rows[n];
        openrac_front_server* server = &g_servers[n];
        char address[MP_ADDRESS_BYTES];

        mp_net_address(address, row->host, row->port);
        memset(server, 0, sizeof *server);
        server->key = text_hash(address);
        server->players = row->players;
        server->capacity = row->capacity;
        server->games = row->games;
        server->ping = row->ping_ms >= 0 ? row->ping_ms : mp_city_ping(row->index);
        server->friends = row->friends_here;
        server->admins = row->admins;
        server->flags |= row->index == net_login.region && srv.login == LOGIN_READY
                             ? OPENRAC_FRONT_SERVER_HERE
                             : 0u;
        server->flags |= row->friends_here > 0 ? OPENRAC_FRONT_SERVER_FRIENDS : 0u;
        server->flags |= row->locked ? OPENRAC_FRONT_SERVER_LOCKED : 0u;
        server->flags |= row->voice ? OPENRAC_FRONT_SERVER_VOICE : 0u;
        server->flags |= row->ranked ? OPENRAC_FRONT_SERVER_RANKED : 0u;
        server->flags |= !row->live && !row->pending ? OPENRAC_FRONT_SERVER_AWAY : 0u;
        server->flags |=
            row->hub || mp_net_official(row->host) ? OPENRAC_FRONT_SERVER_OFFICIAL : 0u;
        server->flags |= row->added ? OPENRAC_FRONT_SERVER_OWN : 0u;

        if (g_profile != NULL) {
            server->flags |=
                listed_address(
                    g_profile->favourites, g_profile->favourite_count, address, row->host
                )
                    ? OPENRAC_FRONT_SERVER_FAVOURITE
                    : 0u;
            server->flags |=
                listed_address(g_profile->recent, g_profile->recent_count, address, row->host)
                    ? OPENRAC_FRONT_SERVER_RECENT
                    : 0u;
        }

        rac3_front_copy(server->name, sizeof server->name, row->name);
        rac3_front_copy(server->region, sizeof server->region, row->region);
        rac3_front_copy(server->about, sizeof server->about, row->description);

        for (int mode = 0; mode < COUNT(MODES); mode++) {
            if (row->modes & 1 << mode) {
                const size_t used = strlen(server->offers);

                snprintf(
                    server->offers + used,
                    sizeof server->offers - used,
                    "%s%s",
                    used ? ", " : "",
                    openrac_say(MODES[mode])
                );
            }
        }

        state->server_count = n + 1;
    }

    state->servers = g_servers;
}

int rac3_front_server(uint64_t key) {
    int count;
    const mp_server_row* rows = mp_servers(&count);

    for (int n = 0; n < count; n++) {
        char address[MP_ADDRESS_BYTES];

        mp_net_address(address, rows[n].host, rows[n].port);

        if (text_hash(address) == key) {
            return n;
        }
    }

    return -1;
}

/* ---- The games ---- */

static openrac_front_game g_games[32];

/* The list's own filters, beside those mp_filters.c keeps. Their ids follow its rows. */
enum {
    FILTER_MAP = 100,
    FILTER_FRIENDS,
    FILTER_WAITING,
    FILTER_SEATS,
};

static int g_filter_map = -1, g_filter_friends, g_filter_waiting;
static uint64_t g_shown_game;

/* Returns the key of the game with world id `world`. */
static uint64_t world_key(int32_t world) {
    return (uint64_t)(uint32_t)world | 1ull << 40;
}

int32_t rac3_front_world(uint64_t key) {
    for (int n = 0; n < lobby.games_count; n++) {
        if (world_key(lobby.games[n].world) == key) {
            return lobby.games[n].world;
        }
    }

    return 0;
}

void rac3_front_show_game(uint64_t key) {
    g_shown_game = key;
}

/* Reads option `option` of a listed game (func_L39_006CC458). */
static int listed_option(const game_advert* ad, int option) {
    static gaddr listing;

    if (listing == 0) {
        listing = openrac_guest_static(LISTING_BYTES);
    }

    GREF(int32_t, listing + LISTING_MOST) = ad->max_players;
    GREF(int32_t, listing + LISTING_LEAST) = ad->min_players;
    GREF(int32_t, listing + LISTING_LEVEL) = ad->level;
    GREF(int32_t, listing + LISTING_SKILL) = ad->skill;
    GREF(int32_t, listing + LISTING_RULES) = ad->rules;
    GREF(int32_t, listing + LISTING_FIELD1) = ad->field1;
    GREF(int32_t, listing + LISTING_FIELD1 + 4u) = ad->field2;
    GREF(int32_t, listing + LISTING_FIELD1 + 8u) = ad->field3;

    return mp_func_L39_006CC458(option, listing);
}

void rac3_front_describe_rules(char* out, size_t size, const front_rules* rules) {
    const struct {
        int on;
        const char* text;
    } EXTRAS[] = {
        {rules->ammo, ", unlimited ammo"},
        {rules->armed, ", start armed"},
        {rules->boots, ", charge boots"},
    };

    int weapons = 0;
    int last = 0;
    char only[32] = "";

    for (int n = 0; n < 8; n++) {
        if (rules->weapons >> n & 1u) {
            weapons++;
            last = n;
        }
    }

    if (weapons == 1) {
        rac3_front_text(only, sizeof only, GREF(int32_t, WEAPON_TEXTS + 4u * (gaddr)last));
        openrac_say_with(out, size, "{0} only", (const char* const[]){only, NULL});
    } else if (weapons == 8 || weapons == 0) {
        rac3_front_copy(out, size, openrac_say(weapons ? "All weapons" : "Wrench only"));
    } else {
        openrac_say_count(out, size, weapons, "{0} of 8 weapons", "{0} of 8 weapons", NULL);
    }

    if (!rules->deathmatch || rules->vehicles) {
        const size_t used = strlen(out);

        rac3_front_copy(
            out + used, size - used, openrac_say(rules->vehicles ? ", vehicles" : ", no vehicles")
        );
    }

    for (int n = 0; n < COUNT(EXTRAS); n++) {
        const size_t used = strlen(out);

        if (EXTRAS[n].on) {
            rac3_front_copy(out + used, size - used, openrac_say(EXTRAS[n].text));
        }
    }
}

/* Writes the rules of the listed game `ad`. */
static void describe_rules(char* out, size_t size, const game_advert* ad) {
    front_rules rules = {
        .vehicles = !listed_option(ad, LISTED_NO_VEHICLES),
        .deathmatch = (ad->field3 >> 11 & 3) == FRONT_DEATHMATCH,
        .ammo = listed_option(ad, LISTED_AMMO),
        .armed = listed_option(ad, LISTED_ARMED),
        .boots = listed_option(ad, LISTED_BOOTS),
    };

    for (int n = 0; n < 8; n++) {
        rules.weapons |= listed_option(ad, LISTED_WEAPON + n) ? 0u : 1u << n;
    }

    rac3_front_describe_rules(out, size, &rules);
}

/* A listed name's characters: the city's and the rematch's numbers follow it. */
#define NAME_LENGTH 18

/* Copies a listed game's name without the spaces the lobby pads it with. */
static void game_name(char* out, size_t size, const char* name) {
    rac3_front_copy(out, size < NAME_LENGTH + 1 ? size : NAME_LENGTH + 1, name);

    for (size_t length = strlen(out); length > 0 && out[length - 1] == ' '; length--) {
        out[length - 1] = 0;
    }
}

static int friends_in(const listed_game* game) {
    int friends = game->policy.host_key[0] != 0 && friend_by_key(game->policy.host_key) != NULL;

    for (int n = 0; n < game->ad.roster.count; n++) {
        friends +=
            game->ad.roster.account[n] > 0 && mp_room_friend((uint64_t)game->ad.roster.account[n]);
    }

    for (int n = 0; n < g_live_count && friends == 0; n++) {
        const live_player* live = &g_live[n];

        friends += live->peer != NULL && strcmp(live->peer->game, game->code) == 0
                   && (live->peer->friend_here || friend_by_key(live->hex) != NULL);
    }

    return friends;
}

static void fill_game(openrac_front_game* out, const listed_game* game) {
    const mp_listing* policy = &game->policy;
    const char* reason = mp_filter_reason(game->world);
    int invitations;
    const mp_invitation* inbox = mp_inbox(&invitations);

    memset(out, 0, sizeof *out);
    out->key = world_key(game->world);
    out->map = (int)(game->ad.field3 >> 3 & 31) - 1;
    out->mode = game->ad.field3 >> 11 & 3;
    out->players = game->players;
    out->most = game->max;
    out->ping = policy->host_ms >= 0 ? policy->host_ms : -1;
    out->minutes = listed_option(&game->ad, LISTED_TIME) * 5;
    out->flags |= policy->flags & MP_LOCKED ? OPENRAC_FRONT_GAME_LOCKED : 0u;
    out->flags |=
        policy->flags & MP_FULL || game->players >= game->max ? OPENRAC_FRONT_GAME_FULL : 0u;
    out->flags |= policy->flags & MP_VOICE ? OPENRAC_FRONT_GAME_VOICE : 0u;
    out->flags |= policy->flags & MP_TRUSTED ? OPENRAC_FRONT_GAME_TRUSTED : 0u;
    out->flags |= policy->phase ? OPENRAC_FRONT_GAME_STARTED : 0u;
    out->flags |= policy->inputs == 15 || policy->inputs == 47 ? OPENRAC_FRONT_GAME_PADS : 0u;
    out->flags |= policy->inputs == 16 ? OPENRAC_FRONT_GAME_KEYS : 0u;
    out->flags |= friends_in(game) ? OPENRAC_FRONT_GAME_FRIENDS : 0u;
    out->flags |= !mp_filter_joinable(game->world) ? OPENRAC_FRONT_GAME_REFUSED : 0u;

    for (int n = 0; n < invitations; n++) {
        out->flags |= strcmp(inbox[n].from.game, game->code) == 0 ? OPENRAC_FRONT_GAME_INVITED : 0u;
    }

    game_name(out->name, sizeof out->name, game->ad.name);

    /* The name Quick Match gives a room (mp_match.c). Any other is a player's own. */
    if (strcmp(out->name, "Quick Match") == 0) {
        rac3_front_copy(out->name, sizeof out->name, openrac_say("Quick Match"));
    }

    rac3_front_copy(out->host, sizeof out->host, game->host);
    rac3_front_write_map_name(out->map_name, sizeof out->map_name, out->map, policy->custom);
    rac3_front_copy(out->mode_name, sizeof out->mode_name, rac3_front_mode_name(out->mode, 0));

    /* Of the reasons against joining, this one is this console's alone. */
    if (mp_net_map_seats(out->map) < rac3_front_seats()) {
        out->flags |= OPENRAC_FRONT_GAME_REFUSED;
        reason = "Two players cannot share the screen on this map.";
    } else if (policy->custom != 0 && rac3_front_seats() > 1) {
        out->flags |= OPENRAC_FRONT_GAME_REFUSED;
        reason = "Custom maps are for one player on each console.";
    }

    rac3_front_copy(out->reason, sizeof out->reason, reason != NULL ? openrac_say(reason) : "");
    describe_rules(out->rules, sizeof out->rules, &game->ad);

    for (int n = 0; n < game->ad.roster.count && n < COUNT(out->people); n++) {
        copy_player(
            out->people[n],
            sizeof out->people[n],
            game->ad.roster.name[n],
            sizeof game->ad.roster.name[n]
        );
        out->seated = n + 1;
    }

    if (out->name[0] == 0) {
        openrac_say_with(
            out->name, sizeof out->name, "{0}'s game", (const char* const[]){out->host, NULL}
        );
    }
}

static void fill_games(openrac_front_state* state) {
    int count = 0;

    for (int n = 0; n < lobby.games_count; n++) {
        const listed_game* game = &lobby.games[n];

        fill_game(&g_games[count], game);

        const openrac_front_game* shown = &g_games[count];

        const int hidden = !mp_filters_show(&game->policy, game->max - game->players)
                           || (g_filter_map >= 0 && shown->map != g_filter_map)
                           || (g_filter_friends && !(shown->flags & OPENRAC_FRONT_GAME_FRIENDS))
                           || (g_filter_waiting && shown->flags & OPENRAC_FRONT_GAME_STARTED);

        state->link.friend_games += shown->flags & OPENRAC_FRONT_GAME_FRIENDS ? 1 : 0;
        state->filtered += hidden;
        count += !hidden;
    }

    state->games = g_games;
    state->game_count = count;
    state->searching = lobby.list_waiting;
}

/* ---- The filters ---- */

static openrac_front_option g_filters[MP_FILTER_COUNT + 4];

/* Adds a filter with its heading's colon taken care of by the screens. `label` is English. */
static openrac_front_option* add_filter(int* count, int id, int kind, const char* label) {
    openrac_front_option* option = &g_filters[(*count)++];

    memset(option, 0, sizeof *option);
    option->id = id;
    option->kind = kind;
    option->enabled = 1;
    rac3_front_copy(option->label, sizeof option->label, openrac_say(label));
    openrac_to_capitals(option->label);

    return option;
}

/* Returns whether a filter's choices are only Off and On. */
static int is_switch(int row) {
    return mp_filter_value(0, row, 1) != NULL && mp_filter_value(0, row, 2) == NULL;
}

/* Returns the choice a filter has until the player changes it: every platform is shown, and the
 * games of blocked players are hidden. */
static int filter_default(int row) {
    return (row >= MP_FILTER_WINDOWS && row <= MP_FILTER_OTHER) || row == MP_FILTER_BLOCKS;
}

void rac3_front_fill_filters(openrac_front_state* state) {
    int count = 0;
    openrac_front_option* map = add_filter(&count, FILTER_MAP, OPENRAC_FRONT_OPTION_CHOICE, "Map");

    snprintf(
        map->value,
        sizeof map->value,
        "%s",
        g_filter_map < 0 ? openrac_say("maps|Any") : rac3_front_map_name(g_filter_map)
    );
    add_filter(&count, FILTER_FRIENDS, OPENRAC_FRONT_OPTION_TOGGLE, "With friends only")->on =
        g_filter_friends;
    add_filter(&count, FILTER_WAITING, OPENRAC_FRONT_OPTION_TOGGLE, "Hide started games")->on =
        g_filter_waiting;
    state->filters_on = g_filter_map >= 0 || g_filter_friends || g_filter_waiting;

    /* It hides nothing: who joins from here is chosen where the games are. */
    openrac_front_option* seats =
        add_filter(&count, FILTER_SEATS, OPENRAC_FRONT_OPTION_CHOICE, "Players on this screen");
    snprintf(seats->value, sizeof seats->value, "%d", rac3_front_seats());

    for (int row = 0; row < mp_filter_count(0) && count < COUNT(g_filters); row++) {
        const int choice = mp_filter_choice(0, row);
        const int toggles = is_switch(row);

        openrac_front_option* option = add_filter(
            &count,
            row + 1,
            toggles ? OPENRAC_FRONT_OPTION_TOGGLE : OPENRAC_FRONT_OPTION_CHOICE,
            mp_filter_name(0, row)
        );
        const char* value = mp_filter_value(0, row, choice);

        option->on = toggles && choice == 1;
        rac3_front_copy(
            option->value, sizeof option->value, value != NULL ? openrac_say(value) : ""
        );
        state->filters_on |= choice != filter_default(row);
    }

    state->filters = g_filters;
    state->filter_count = count;
}

void rac3_front_filter(int id, int by) {
    if (id == 0) {
        g_filter_map = -1;
        g_filter_friends = g_filter_waiting = 0;

        for (int row = 0; row < mp_filter_count(0); row++) {
            for (int guard = 0; guard < 16 && mp_filter_choice(0, row) != filter_default(row);
                 guard++) {
                mp_filter_step(0, row, 1);
            }
        }
    } else if (id == FILTER_MAP) {
        g_filter_map = (g_filter_map + 1 + by + FRONT_MAPS + 1) % (FRONT_MAPS + 1) - 1;
    } else if (id == FILTER_FRIENDS) {
        g_filter_friends = by;
    } else if (id == FILTER_WAITING) {
        g_filter_waiting = by;
    } else if (id == FILTER_SEATS) {
        rac3_front_seats_step();
    } else if (id <= mp_filter_count(0)) {
        /* A toggle says what it wants to be; a choice says which way. */
        if (!is_switch(id - 1)) {
            mp_filter_step(0, id - 1, by);
        } else if (mp_filter_choice(0, id - 1) != by) {
            mp_filter_step(0, id - 1, 1);
        }
    }
}

/* ---- The room ---- */

static openrac_front_person g_people[64];

/* The room's listing, kept after the list no longer has it. */
static struct {
    char code[8];
    game_advert ad;
    int flags, known;
} g_room;

static void follow_room(void) {
    const listed_game* game = game_by_code(room.code);

    if (strcmp(g_room.code, room.code) != 0) {
        memset(&g_room, 0, sizeof g_room);
        memcpy(g_room.code, room.code, sizeof g_room.code);
    }

    if (rac3_room_is_host()) {
        g_room.ad = lobby.own;
        g_room.known = 1;
    } else if (game != NULL) {
        g_room.ad = game->ad;
        g_room.known = 1;
    }

    g_room.flags = game != NULL ? game->policy.flags : g_room.flags;
}

/* Fills the players of the game's room, a row for each seat. */
static void fill_seats(openrac_front_state* state) {
    int count = 0;
    int seats_here = 0;

    for (int slot = 0; slot < rac3_room_width() && slot < RAC3_ROOM_MAX; slot++) {
        const rac3_room_player* player = rac3_room_player_at(slot);

        if (player == NULL || !player->present) {
            continue;
        }

        openrac_front_person* person = &g_people[count++];
        const live_player* live = live_by_session(player->session);
        const char* hex = live != NULL ? live->hex : "";
        /* Its slot need not be the one after the first's. */
        const int second = rac3_room_slot_local(slot) == 1;
        char name[33];

        copy_player(name, sizeof name, player->name, sizeof player->name);

        /* The server's name has the player key's tag; a second seat has a name of its own. */
        fill_person(
            person,
            hex,
            0,
            player->session,
            live != NULL && live->member != NULL && !second ? live->member->name : name,
            ""
        );

        if (second) {
            person->key = remember(
                hex,
                person->key & KEY_ACCOUNT ? person->key & ~KEY_ACCOUNT : 0,
                player->session,
                name,
                1
            );
            person->flags |= OPENRAC_FRONT_SECOND_SEAT;
        }

        person->slot = slot;
        person->team = rac3_room_team_play() ? player->team : -1;
        person->skin = player->skin;
        person->flags |= player->ready || player->session == room.host ? OPENRAC_FRONT_READY : 0u;
        person->flags |= player->session == room.host ? OPENRAC_FRONT_HOST : 0u;
        person->flags |= player->session == srv.session ? OPENRAC_FRONT_SELF : 0u;
        rac3_front_text(
            person->skin_name, sizeof person->skin_name, rac3_mp_ui_skin_text(player->skin)
        );

        if (person->clan[0] == 0) {
            rac3_front_copy(person->clan, sizeof person->clan, player->clan);
        }

        if (player->session == srv.session) {
            seats_here++;
        }

        const int loading = mp_custom_loading(player->session);

        /* Who has no map yet is not ready, whatever they pressed on the last one. */
        if (loading >= 0) {
            person->flags =
                (person->flags & ~(uint32_t)OPENRAC_FRONT_READY) | OPENRAC_FRONT_LOADING;
            person->download = loading == RAC3_MAP_FAILED ? -1 : loading;
        }

        const member* seat = mp_net_room_member(player->session);

        person->flags |= seat != NULL && seat->away ? OPENRAC_FRONT_AWAY : 0u;
    }

    state->people = g_people;
    state->people_count = count;
    state->match.can_ready = seats_here > 0;
}

/* Lists the skins to choose from. Both players on a console play with the account of the first,
 * so both may wear what that account has. */
static void fill_skins(openrac_front_state* state) {
    static char names[32][32];
    static const char* pointers[32];
    static int32_t ids[32];
    int count = 0;

    for (int skin = 0; skin < COUNT(names) && rac3_mp_ui_skin_text(skin) != 0; skin++) {
        if (rac3_mp_ui_skin_allowed(skin, 0)) {
            rac3_front_text(names[count], sizeof names[count], rac3_mp_ui_skin_text(skin));
            pointers[count] = names[count];
            ids[count++] = skin;
        }
    }

    state->skins = pointers;
    state->skin_ids = ids;
    state->skin_count = count;
}

/* Returns what of the server's own map the room waits for. */
static int map_wait(void) {
    const int own = mp_custom_loading(srv.session);

    if (own >= 0) {
        return own == RAC3_MAP_FAILED ? OPENRAC_FRONT_MAP_FAILED : OPENRAC_FRONT_MAP_OWN;
    }

    return mp_custom_all_ready() ? OPENRAC_FRONT_MAP_HERE : OPENRAC_FRONT_MAP_OTHERS;
}

/* The eight teams' names, in the order of func_L39_0066C7D8's table. */
static void fill_team_names(openrac_front_match* match) {
    static const int TEXTS[] = {0x0F1A, 0x0F1B, 0x0F1C, 0x0F1D, 0x0F20, 0x0F1F, 0x1644, 0x0F1E};

    for (int team = 0; team < COUNT(match->team_names); team++) {
        rac3_front_text(match->team_names[team], sizeof match->team_names[team], TEXTS[team]);
    }
}

static void fill_room(openrac_front_state* state) {
    openrac_front_match* match = &state->match;
    const gaddr settings = GREF(gaddr, GAME_SETTINGS);
    const rac3_room_player* own = NULL;

    follow_room();
    fill_seats(state);
    fill_skins(state);

    match->host = rac3_room_is_host();
    match->team_play = rac3_room_team_play();
    match->teams = rac3_mp_ui_teams();
    match->players = rac3_room_count();
    match->ready = rac3_room_ready_count();
    match->most = rac3_room_width();
    match->countdown = rac3_room_countdown();
    match->can_start = match->host && match->ready >= match->players && match->countdown < 0
                       && mp_custom_all_ready();
    /* The host is always ready: starting is up to them. */
    match->can_ready =
        match->can_ready && !match->host && match->countdown < 0 && mp_custom_ready();
    match->map_wait = map_wait();
    match->download = mp_custom_loading(srv.session);
    match->locked = (g_room.flags & MP_LOCKED) != 0;
    match->map = settings != 0 ? GREF(int32_t, settings + SETTINGS_LEVEL) - FRONT_FIRST_LEVEL : -1;
    match->mode = settings != 0 ? GREF(int32_t, settings + SETTINGS_MODE) : -1;
    match->my_team = -1;

    for (int slot = 0; slot < rac3_room_width() && own == NULL; slot++) {
        const rac3_room_player* player = rac3_room_player_at(slot);

        own = player != NULL && player->present && player->session == srv.session ? player : NULL;
    }

    if (own != NULL) {
        match->my_team = match->team_play ? own->team : -1;
        state->me.flags |= rac3_room_ready_here() || match->host ? OPENRAC_FRONT_READY : 0u;
    }

    rac3_front_write_map_name(
        match->map_name, sizeof match->map_name, match->map, mp_custom_room()
    );
    rac3_front_copy(
        match->mode_name,
        sizeof match->mode_name,
        rac3_front_mode_name(match->mode, match->team_play)
    );

    const member* host = mp_net_room_member(room.host);

    rac3_front_copy(match->host_name, sizeof match->host_name, host != NULL ? host->name : "");

    if (g_room.known) {
        match->minutes = listed_option(&g_room.ad, LISTED_TIME) * 5;
        game_name(match->name, sizeof match->name, g_room.ad.name);
        describe_rules(match->rules, sizeof match->rules, &g_room.ad);
    }

    snprintf(
        match->voice,
        sizeof match->voice,
        "%s",
        openrac_say(
            !openrac_online.voice.mode       ? "voice|Off"
            : openrac_online.voice.mode == 2 ? "Team only"
                                             : "Everyone"
        )
    );

    fill_team_names(match);
}

/* ---- The results ---- */

/* What a report and an admin's act offer to choose from. */
static void fill_moderation(openrac_front_state* state) {
    static const char* reasons[8];
    int count = 0;

    while (count < COUNT(reasons) && mp_admin_reason(count) != NULL) {
        reasons[count] = mp_admin_reason(count);
        count++;
    }

    state->reasons = reasons;
    state->reason_count = count;
    state->game_mutes = mp_admin_game_mutes();
    state->penalty_limit = mp_admin_limit();
    rac3_front_copy(state->report_issuer, sizeof state->report_issuer, mp_report_issuer());
}

static openrac_front_result g_results[RAC3_ROOM_MAX];

static void fill_results(openrac_front_state* state) {
    /* The columns the game's own page has, by mode. */
    static const char* const HEADS[FRONT_MODES][5] = {
        {"column|KILLS", "column|DEATHS", "column|NODES", NULL, NULL},
        {"column|KILLS", "column|DEATHS", "column|CAPTURES", "column|RETURNS", NULL},
        {"column|KILLS", "column|DEATHS", "column|SUICIDES", NULL, NULL},
    };
    const int mode = GREF(int32_t, RESULTS + RESULTS_MODE);
    const int in_teams = mode != FRONT_DEATHMATCH || GREF(int32_t, RESULTS + RESULTS_IN_TEAMS) != 0;
    const int winner = GREF(int32_t, RESULTS + RESULTS_WINNER);
    int count = 0;

    if (mode < 0 || mode >= FRONT_MODES) {
        return;
    }

    state->result_icons = openrac_game_option("game_score_badges", 1);

    for (int slot = 0; slot < rac3_mp_wide_slots() && slot < RAC3_ROOM_MAX; slot++) {
        const gaddr name = rac3_mp_wide_results(0, slot);

        /* A slot nobody played has no name. */
        if (name == 0 || GREF(uint8_t, name) == 0) {
            continue;
        }

        openrac_front_result* result = &g_results[count++];
        const int32_t session = openrac_online.results[slot].session;

        const struct openrac_chat_member* member = mp_score_player(slot);
        char text[33];

        copy_player(text, sizeof text, (const char*)G(name), 32);
        fill_person(
            &result->person,
            member != NULL ? openrac_social_key(session) : "",
            0,
            member != NULL ? session : 0,
            text,
            ""
        );

        result->team = GREF(int32_t, rac3_mp_wide_results(RESULTS_TEAM_OF, slot));
        result->won = winner >= 0 && (in_teams ? result->team == winner : slot == winner);

        const int suicides = GREF(int16_t, rac3_mp_wide_results(RESULTS_SUICIDES_OF, slot));
        const int kills = GREF(int16_t, rac3_mp_wide_results(RESULTS_COMBAT, slot));
        const int deaths = GREF(int16_t, rac3_mp_wide_results(RESULTS_COMBAT, slot) + 2u);

        /* Past the game's eight slots only the kills and deaths are kept. */
        const int first =
            mode == FRONT_SIEGE ? GREF(uint8_t, RESULTS + RESULTS_NODES + (gaddr)(slot & 7))
            : mode == FRONT_CTF ? GREF(uint8_t, RESULTS + RESULTS_CAPTURES + (gaddr)(slot & 7))
                                : suicides;

        /* The game counts a suicide against the kills. */
        snprintf(result->cells[0], sizeof result->cells[0], "%d", kills - suicides);
        snprintf(result->cells[1], sizeof result->cells[1], "%d", deaths);
        result->cells[2][0] = result->cells[3][0] = result->cells[4][0] = 0;

        if (slot < 8 || mode == FRONT_DEATHMATCH) {
            snprintf(result->cells[2], sizeof result->cells[2], "%d", first);
        }

        if (slot < 8 && mode == FRONT_CTF) {
            snprintf(
                result->cells[3],
                sizeof result->cells[3],
                "%d",
                GREF(uint8_t, RESULTS + RESULTS_RETURNS + (gaddr)slot)
            );
        }

        if (!in_teams && result->won) {
            openrac_say_with(
                state->result_title,
                sizeof state->result_title,
                "{0} wins",
                (const char* const[]){result->person.name, NULL}
            );
        }
    }

    if (winner < 0) {
        rac3_front_text(state->result_title, sizeof state->result_title, TEXT_DRAW);
    } else if (in_teams && winner < COUNT(state->match.team_names)) {
        openrac_say_with(
            state->result_title,
            sizeof state->result_title,
            "{0} team wins",
            (const char* const[]){state->match.team_names[winner], NULL}
        );
    }

    for (int column = 0; column < COUNT(HEADS[mode]); column++) {
        const char* const head = HEADS[mode][column];
        state->result_heads[column] = head != NULL ? openrac_say(head) : NULL;
    }

    state->match.team_play = in_teams;
    state->results = g_results;
    state->result_count = count;
}

/* ---- The lobby's rooms and the talk ---- */

static openrac_front_room g_rooms[32];
static openrac_front_line g_lines[128];

static void fill_rooms(openrac_front_state* state) {
    const mp_room_list* rooms = mp_rooms();

    for (int n = 0; n < rooms->count && n < COUNT(g_rooms); n++) {
        g_rooms[n] = (openrac_front_room){.id = n,
                                          .players = rooms->rows[n].players,
                                          .most = 64,
                                          .here = n == rooms->selected};
        rac3_front_copy(g_rooms[n].name, sizeof g_rooms[n].name, rooms->rows[n].name);
        state->room_count = n + 1;
    }

    state->rooms = g_rooms;

    int count;

    const struct openrac_chat_member* players = mp_room_players(&count);

    for (int n = 0; n < count && n < COUNT(g_people); n++) {
        fill_person(
            &g_people[n],
            openrac_social_key(players[n].session),
            players[n].account,
            players[n].session,
            players[n].name,
            ""
        );
        state->people_count = n + 1;
    }

    state->people = g_people;
}

/* Copies a sender's name without its tag. Every account without a name is "Player", so there the
 * tag stays. */
static void copy_sender(char* out, size_t size, const char* name) {
    openrac_front_person sender = {0};

    name_person(&sender, name, "");

    const int unnamed = strcmp(sender.name, "Player") == 0 && sender.tag[0] != 0;

    rac3_front_copy(out, size, unnamed ? name : sender.name);
}

/* Copies a line of chat. `id` grows with every line, whichever list it came from. */
static void copy_line(openrac_front_line* out, const struct openrac_chat_line* line, uint64_t id) {
    memset(out, 0, sizeof *out);
    out->id = id;
    out->session = line->sender;
    out->team = line->team;
    out->kind = line->sender == 0             ? OPENRAC_FRONT_LINE_SYSTEM
                : line->channel == 2          ? OPENRAC_FRONT_LINE_TEAM
                : line->destination == 0      ? OPENRAC_FRONT_LINE_CHAT
                : line->sender == srv.session ? OPENRAC_FRONT_LINE_WHISPER_SENT
                                              : OPENRAC_FRONT_LINE_WHISPER;
    out->flags =
        line->sender != 0 ? common_flags(openrac_social_key(line->sender), 0, line->sender) : 0;
    copy_sender(out->name, sizeof out->name, line->name);
    rac3_front_copy(out->text, sizeof out->text, line->text);

    /* A message sent in private names who it went to. */
    if (out->kind == OPENRAC_FRONT_LINE_WHISPER_SENT) {
        const live_player* to = live_by_session(line->destination);

        if (to != NULL) {
            copy_sender(
                out->name, sizeof out->name, to->member != NULL ? to->member->name : to->peer->name
            );
        }
    }
}

static void fill_lines(openrac_front_state* state) {
    int talked, private_lines;
    const struct openrac_chat_line* talk = openrac_online.history;
    const struct openrac_chat_line* whispers = mp_whispers(&private_lines);
    int64_t before = 0;
    int same = 0;
    int count = 0;

    if (room.in) {
        talked = openrac_online.lines;
    } else {
        talk = mp_room_lines(&talked);
    }

    /* Both lists run by time, so the older head comes next. */
    for (int a = 0, b = 0; (a < talked || b < private_lines) && count < COUNT(g_lines);) {
        const int whisper = a == talked || (b < private_lines && whispers[b].time < talk[a].time);

        const struct openrac_chat_line* line = whisper ? &whispers[b++] : &talk[a++];

        same = line->time == before ? same + 1 : 0;
        before = line->time;
        copy_line(&g_lines[count++], line, (uint64_t)line->time * 256u + (uint64_t)(same & 255));
    }

    state->lines = g_lines;
    state->line_count = count;
}

/* ---- The connection and the player ---- */

static void fill_link(openrac_front_state* state) {
    openrac_front_link* link = &state->link;
    const mp_connection_info info = mp_connection();
    const int region = net_login.region;

    link->ping = info.server_ms;
    link->loss = info.loss_percent < 0.0 ? -1 : (int)(info.loss_percent + 0.5);
    link->udp = info.bound ? 1 : info.running ? 0 : -1;
    link->secure = info.tls;

    if (region >= 0 && region < lobby.regions_count) {
        const net_city* city = &lobby.regions[region];
        char name[64];

        link->players = city->players;
        link->games = city->live ? city->games : lobby.games_count;
        mp_net_server_name(mp_net_city_host(city), city->port, city->server, name);
        rac3_front_copy(link->server, sizeof link->server, name);
        rac3_front_copy(link->region, sizeof link->region, mp_net_city_region(city));
    } else if (net_login.direct) {
        /* The one server named to the game, before it is in a list. */
        char name[64];

        mp_net_server_name(net_login.host, atoi(net_login.port), "", name);
        rac3_front_copy(link->server, sizeof link->server, name);
    }

    /* The first four bytes, as people read them out: "A4:19:7C:02". */
    if (strlen(info.certificate) >= 8) {
        snprintf(
            link->fingerprint,
            sizeof link->fingerprint,
            "%.2s:%.2s:%.2s:%.2s",
            info.certificate,
            info.certificate + 2,
            info.certificate + 4,
            info.certificate + 6
        );

        for (char* c = link->fingerprint; *c != 0; c++) {
            *c = (char)toupper((unsigned char)*c);
        }
    }
}

static void fill_me(openrac_front_state* state) {
    openrac_front_person* me = &state->me;

    fill_person(
        me,
        g_profile != NULL ? g_profile->key : openrac_social_key(srv.session),
        net_login.account > 0 ? (uint64_t)net_login.account : 0,
        srv.session,
        net_login.name,
        g_profile != NULL ? g_profile->tag : ""
    );
    me->flags |= OPENRAC_FRONT_SELF | OPENRAC_FRONT_ONLINE_NOW;
    me->flags |= net_login.account <= 0 ? OPENRAC_FRONT_GUEST : 0u;
    me->flags &= ~(uint32_t)OPENRAC_FRONT_IS_FRIEND;

    if (g_profile != NULL && g_profile->clan.name[0] != 0) {
        rac3_front_copy(me->clan, sizeof me->clan, g_profile->clan.tag);
    }

    if (me->platform == OPENRAC_FRONT_NO_CARD) {
        const struct openrac_player_card card =
            {.visibility = 2,
             .platform = openrac_online.filters.platform,
             .input = openrac_online.input,
             .official = 1};
        card_person(me, &card);
        me->version[0] = 0;
    }
}

/* ---- The map on show ---- */

static void fill_map(openrac_front_state* state) {
    int map = -1;
    int in_room = 0;

    switch (openrac_front_screen()) {
        case OPENRAC_FRONT_CREATE:
            return; /* mp_front_create.c shows the map chosen there */
        case OPENRAC_FRONT_STAGING:
        case OPENRAC_FRONT_RESULTS:
        case OPENRAC_FRONT_MAP_LOADS:
            map = state->match.map;
            in_room = 1;
            break;
        default:
            for (int n = 0; n < state->game_count; n++) {
                map = g_games[n].key == g_shown_game || map < 0 ? g_games[n].map : map;
            }

            break;
    }

    if (map >= 0 && map < FRONT_MAPS) {
        state->map_picture = RAC3_FRONT_MAP_PHOTO + map;
        state->map_plan = RAC3_FRONT_MAP_PLAN + map;
    }

    /* The room's own map has its own pictures, once it is here. */
    if (in_room && mp_custom_room() != 0) {
        openrac_game_ui_image image;

        state->map_picture = rac3_front_picture(RAC3_FRONT_CUSTOM_PHOTO, &image)
                                 ? RAC3_FRONT_CUSTOM_PHOTO
                                 : state->map_picture;
        state->map_plan = rac3_front_picture(RAC3_FRONT_CUSTOM_PLAN, &image)
                              ? RAC3_FRONT_CUSTOM_PLAN
                              : state->map_plan;
    }
}

/* ---- LOADING ---- */

/* The game's record of the match that starts (func_L39_00677FD8 fills it). */
#define LOADING OPENRAC_LDATA(39, RAC3_LADDR(39, 0x00352CE0u))
#define LOADING_HIDDEN 0u /* a byte for each rule: 1 leaves it out */
/* On the PAL disc some of the texts begin with a mark, which is not read. */
#ifdef RAC3_PAL
#define LOADING_MARK 1u
#else
#define LOADING_MARK 0u
#endif
#define LOADING_GOAL (0x5A0u + LOADING_MARK)
#define LOADING_WEAPONS 0x6ACu  /* a byte for each of the eight: 1 has it */
#define LOADING_WEAPON_ART 0x24 /* the first one's texture in the lobby's level */

/*
 * The rules' texts by their place in the record. The map and the mode stand on the photo.
 * The game leaves a rule out when it is as usual. A `usual` one has its text all the same
 * ("Vehicles Allowed"), in every mode or in the ones with bases; the others' text may be the
 * last match's.
 */
enum {
    NEVER_USUAL,
    USUAL,
    USUAL_WITH_BASES
};

static const struct {
    uint16_t label, value;
    uint8_t usual;
} LOADING_RULES[] = {
    {0x2E0 + LOADING_MARK, 0x040, NEVER_USUAL},
    {0x300 + LOADING_MARK, 0x180, NEVER_USUAL},
    {0x320 + LOADING_MARK, 0x1C0, NEVER_USUAL},
    {0x340 + LOADING_MARK, 0x1A0, NEVER_USUAL},
    {0x1E0, 0, USUAL},
    {0x200, 0, USUAL},
    {0x220, 0, USUAL_WITH_BASES},
    {0x240, 0, USUAL_WITH_BASES},
    {0x260 + LOADING_MARK, 0, NEVER_USUAL},
    {0x280 + LOADING_MARK, 0, NEVER_USUAL},
    {0x2A0 + LOADING_MARK, 0, NEVER_USUAL},
};

#define LOADING_FIRST_RULE 2

void rac3_front_fill_loading(openrac_front_state* state) {
    static openrac_front_fact terms[COUNT(LOADING_RULES)];
    const int bases = GREF(int32_t, GREF(gaddr, GAME_SETTINGS) + 0x180u) != FRONT_DEATHMATCH;
    int count = 0;

    /* What sets this match apart comes first, as the game lists it; the usual rules follow. */
    for (int usual = 0; usual < 2; usual++) {
        for (int n = LOADING_FIRST_RULE; n < COUNT(LOADING_RULES); n++) {
            openrac_front_fact* term = &terms[count];
            const int kind = LOADING_RULES[n].usual;

            if ((GREF(uint8_t, LOADING + LOADING_HIDDEN + (gaddr)n) != 0) != usual) {
                continue;
            }

            if (usual && (kind == NEVER_USUAL || (kind == USUAL_WITH_BASES && !bases))) {
                continue;
            }

            term->value[0] = 0;
            copy_guest(term->label, sizeof term->label, LOADING + LOADING_RULES[n].label);

            if (LOADING_RULES[n].value != 0) {
                copy_guest(term->value, sizeof term->value, LOADING + LOADING_RULES[n].value);
            }

            count += term->label[0] != 0;
        }
    }

    state->terms = terms;
    state->term_count = count;
    copy_guest(state->goal, sizeof state->goal, LOADING + LOADING_GOAL);
    state->weapon_count = COUNT(state->weapon_pictures);
    state->weapons_on = 0;

    for (int n = 0; n < state->weapon_count; n++) {
        state->weapon_pictures[n] = RAC3_FRONT_TEXTURE + LOADING_WEAPON_ART + n;
        state->weapons_on |= (uint32_t)(GREF(uint8_t, LOADING + LOADING_WEAPONS + (gaddr)n) != 0)
                             << n;
    }
}

/* ---- The whole ---- */

/* Returns where the game is, by the lobby's own screen; between two screens it stays. */
static int current_stage(void) {
    static int stage;
    gaddr object = 0;
    const int screen = rac3_mp_ui_screen(&object);

    /* Between two servers the hub's login alone keeps the menus up. */
    const int logged_in = srv.login == LOGIN_READY || mp_net_hub_logged_in();

    if (!lobby.connected || !logged_in || GREF(int32_t, NET_LOCAL_PLAY) != 0) {
        /* A dropped connection keeps the room's screen while it is taken up again. */
        if (!mp_reconnect().reconnecting) {
            stage = OPENRAC_FRONT_STAGE_NONE;
        }

        return stage;
    }

    switch (screen) {
        case -1:
            break;
        case SCREEN_STAGING:
            stage = room.in ? OPENRAC_FRONT_STAGE_ROOM : stage;
            break;
        case SCREEN_RESULTS:
            stage = OPENRAC_FRONT_STAGE_RESULTS;
            break;
        case SCREEN_HUB:
        case SCREEN_CREATE:
        case SCREEN_FIND:
        case SCREEN_INFO:
        case SCREEN_DETAILS:
        case SCREEN_CITY:
        case SCREEN_CLAN_LOBBY:
        case SCREEN_STATS:
        case SCREEN_CITIES:
            stage = OPENRAC_FRONT_STAGE_MENU;
            break;
        default:
            /* The login's pages come before the menus; anything over a page leaves it as it is. */
            stage = stage == OPENRAC_FRONT_STAGE_NONE ? OPENRAC_FRONT_STAGE_NONE : stage;
            break;
    }

    return stage;
}

/* A server's rules, for the player to accept or to read again. */
static void fill_rules(openrac_front_state* state) {
    const mp_rules_view* view = mp_rules();
    openrac_front_rules* shown = &state->rules;
    char name[64];

    if (view->id == 0) {
        return;
    }

    shown->id = view->id;
    shown->state = view->loading  ? OPENRAC_FRONT_RULES_LOADING
                   : view->failed ? OPENRAC_FRONT_RULES_FAILED
                                  : OPENRAC_FRONT_RULES_READY;
    shown->review = view->review;
    shown->changed = view->changed;
    shown->official = mp_net_official(view->host);
    shown->locked = view->locked;
    mp_net_server_name(view->host, view->port, view->name, name);
    rac3_front_copy(shown->server, sizeof shown->server, name);
    mp_net_address(shown->address, view->host, view->port);
    shown->rules = view->rules;
    shown->privacy = view->privacy;
}

/* Fills local play, which has no server, no talk and nobody else. */
static void fill_local(openrac_front_state* state, int stage) {
    memset(state, 0, sizeof *state);
    state->stage = stage;
    state->local = 1;
    g_profile = NULL;

    if (stage != OPENRAC_FRONT_STAGE_MENU) {
        rac3_front_fill_local(state);
        fill_skins(state);
    }

    fill_team_names(&state->match);

    if (stage == OPENRAC_FRONT_STAGE_RESULTS) {
        fill_results(state);
        state->result_icons = 0;
    }

    fill_map(state);
    rac3_front_fill_create(state);
    rac3_front_fill_messages(state);
    /* The launcher's invitations wait for the online menus. */
    memset(&state->invitation, 0, sizeof state->invitation);
}

int rac3_front_live(openrac_front_state* state) {
    const int local = rac3_front_local_stage();

    if (local != OPENRAC_FRONT_STAGE_NONE) {
        fill_local(state, local);
        return 1;
    }

    const int stage = current_stage();

    /* The first login at a server without a hub comes before the menus, and so do its rules. */
    if (stage == OPENRAC_FRONT_STAGE_NONE) {
        memset(state, 0, sizeof *state);

        if (mp_rules_waiting()) {
            fill_rules(state);
        }

        return state->rules.id != 0;
    }

    memset(state, 0, sizeof *state);
    state->stage = stage;
    fill_rules(state);
    g_profile = openrac_social_read();

    /* Who is here is learnt anew: a session is good for as long as its player is seen. */
    for (int n = 0; n < PLAYERS_MOST; n++) {
        g_players[n].session = 0;
    }

    gather_live();
    fill_link(state);
    fill_me(state);
    fill_servers(state);
    fill_games(state);
    rac3_front_fill_filters(state);

    if (g_profile != NULL) {
        fill_profile(state);
    }

    if (stage == OPENRAC_FRONT_STAGE_MENU) {
        fill_rooms(state);
    } else {
        fill_room(state);
    }

    if (stage == OPENRAC_FRONT_STAGE_RESULTS) {
        fill_results(state);
    }

    fill_lines(state);
    fill_map(state);
    rac3_front_fill_create(state);
    rac3_front_fill_records(state);
    rac3_front_fill_settings(state);
    rac3_front_fill_messages(state);
    fill_moderation(state);

    const mp_match_progress search = mp_match_state();
    const live_player* own = live_by_session(srv.session);

    state->quick_search = search.step >= MP_MATCH_SEARCH && search.step <= MP_MATCH_CREATE;
    state->can_chat = openrac_online.active && openrac_game_option("game_chat", 1);

    /* What the server allows, and whether the player uses it. */
    const int voice = own != NULL && own->member != NULL && own->member->voice == 2;

    state->can_talk = voice && openrac_game_option("game_voice", 0);
    state->voice_off = voice && !state->can_talk;

    if (openrac_online.voice.mode && openrac_online.hud.trouble != NULL) {
        rac3_front_copy(
            state->voice_trouble,
            sizeof state->voice_trouble,
            openrac_say(openrac_online.hud.trouble)
        );
    }

    state->talking =
        openrac_online.hud.talk || (own != NULL && own->member != NULL && own->member->speaking);

    for (int n = 0; n < COUNT(state->quick); n++) {
        state->quick[n] = openrac_online.hud.phrases[n][0] != 0 ? openrac_online.hud.phrases[n]
                                                                : openrac_online.quick[n];
    }

    /* The server's texts of the day, one after the other. */
    for (int n = 0, used = 0; n < 4 && used + 2 < (int)sizeof state->motd; n++) {
        char news[256];

        if (!rac3_mp_ui_news(n, news, sizeof news)) {
            break;
        }

        used += snprintf(
            state->motd + used, sizeof state->motd - (size_t)used, "%s%s", used ? "\n" : "", news
        );
    }

    return 1;
}
