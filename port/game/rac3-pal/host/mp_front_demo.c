/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * TEST ONLY, off unless OPENRAC_RAC3_FRONT_DEMO=SCREEN is set: a made-up server for the online
 * front end, so every screen can be tried and photographed without one. SCREEN is the screen to
 * start on (online, servers, find, create, lobby, staging, results, friends, clan, stats,
 * settings), or rules, rules-long, rules-changed and rules-failed for what a server shows on the way
 * in; rules-first shows it before the menus. The commands work on the made-up data: rooms fill and
 * chat answers. The options of a new game, the filters and the settings are the real ones. What the
 * game would say is in its language; names, chat and the server's own texts stay as they are written
 * here. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_parts.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/host_env.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))
#define LINES_MOST 48
/* The level of the first multiplayer map. */
#define FIRST_MAP 40

static int g_stage;
static int g_ready;
static int g_map_wait; /* this player still downloads the room's map */
static int g_countdown = -1;
static int g_frames;
static int g_shown_map; /* on the game list */
static int g_searching; /* frames of a search still to go */
static int g_line_count;
static uint64_t g_line_id;
static openrac_front_line g_lines[LINES_MOST];

static openrac_front_person g_friends[] = {
    {.key = 11,
     .session = 211,
     .ping = 24,
     .platform = 0,
     .input = 0,
     .rank = 12,
     .team = 0,
     .volume = 100,
     .games = 38,
     .wins = 21,
     .flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_ONLINE_NOW | OPENRAC_FRONT_JOINABLE,
     .name = "Skrunch",
     .tag = "7F3A",
     .clan = "QFRC",
     .where = "Bakisi Isles, Siege",
     .platform_name = "Windows",
     .version = "1.9.0"},
    {.key = 12,
     .session = 212,
     .ping = 41,
     .platform = 1,
     .input = 1,
     .rank = 48,
     .team = 1,
     .volume = 100,
     .games = 12,
     .wins = 7,
     .flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_ONLINE_NOW,
     .name = "Małgosia",
     .tag = "19C2",
     .where = "Lobby",
     .platform_name = "Linux",
     .version = "1.9.0"},
    {.key = 13,
     .session = 213,
     .ping = 88,
     .platform = 3,
     .input = 5,
     .rank = 130,
     .team = 0,
     .volume = 80,
     .games = 4,
     .wins = 1,
     .flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_ONLINE_NOW | OPENRAC_FRONT_JOINABLE,
     .name = "Scorpio",
     .tag = "A04E",
     .clan = "DZO",
     .where = "Hoven Gorge, Deathmatch",
     .platform_name = "Android",
     .version = "1.9.0"},
    {.key = 14,
     .session = 0,
     .ping = -1,
     .platform = 2,
     .input = 4,
     .rank = 5,
     .team = -1,
     .games = 61,
     .wins = 40,
     .flags = OPENRAC_FRONT_IS_FRIEND,
     .name = "Helga",
     .tag = "52BB",
     .clan = "QFRC",
     .platform_name = "macOS",
     .seen = "{0} days ago"},
    {.key = 15,
     .session = 0,
     .ping = -1,
     .platform = OPENRAC_FRONT_NO_CARD,
     .rank = 0,
     .team = -1,
     .games = 3,
     .wins = 0,
     .flags = OPENRAC_FRONT_IS_FRIEND,
     .name = "Slim",
     .tag = "0D91",
     .seen = "{0} weeks ago"},
    {.key = 16,
     .session = 0,
     .ping = -1,
     .platform = 0,
     .input = 3,
     .rank = 0,
     .team = -1,
     .games = -1,
     .wins = -1,
     .flags = OPENRAC_FRONT_REQUESTED | OPENRAC_FRONT_ONLINE_NOW,
     .name = "Jürgen_88",
     .tag = "C7E0",
     .seen = "Just now"},
};

static openrac_front_person g_people[] = {
    {.key = 1,
     .session = 201,
     .slot = 0,
     .ping = 18,
     .platform = 0,
     .input = 1,
     .rank = 31,
     .team = 0,
     .skin = 0,
     .volume = 100,
     .games = -1,
     .wins = -1,
     .flags = OPENRAC_FRONT_SELF | OPENRAC_FRONT_HOST | OPENRAC_FRONT_CAN_TALK,
     .name = "Veradictus",
     .tag = "3B10",
     .clan = "QFRC",
     .where = "Lobby",
     .platform_name = "Windows",
     .version = "1.9.0",
     .skin_name = "Ratchet"},
    {.key = 11,
     .session = 211,
     .slot = 1,
     .ping = 24,
     .platform = 0,
     .input = 0,
     .rank = 12,
     .team = 0,
     .skin = 3,
     .volume = 100,
     .games = 38,
     .wins = 21,
     .flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_READY | OPENRAC_FRONT_CAN_TALK
              | OPENRAC_FRONT_TALKING,
     .powers = 0x3F,
     .name = "Skrunch",
     .tag = "7F3A",
     .clan = "QFRC",
     .where = "Lobby",
     .platform_name = "Windows",
     .version = "1.9.0",
     .skin_name = "Skrunch"},
    {.key = 12,
     .session = 212,
     .slot = 2,
     .ping = 41,
     .platform = 1,
     .input = 1,
     .rank = 48,
     .team = 1,
     .skin = 5,
     .volume = 100,
     .games = 12,
     .wins = 7,
     .flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_READY | OPENRAC_FRONT_CAN_TALK,
     .powers = 0x3F,
     .name = "Małgosia",
     .tag = "19C2",
     .where = "Lobby",
     .platform_name = "Linux",
     .version = "1.9.0",
     .skin_name = "Dr. Nefarious"},
    {.key = 21,
     .session = 221,
     .slot = 3,
     .ping = 132,
     .platform = 3,
     .input = 5,
     .rank = 0,
     .team = 1,
     .skin = 8,
     .volume = 100,
     .games = -1,
     .wins = -1,
     .flags = OPENRAC_FRONT_GUEST | OPENRAC_FRONT_MUTED_CHAT,
     .powers = 0x3F,
     .name = "Guest 4471",
     .tag = "E1E1",
     .where = "Lobby",
     .platform_name = "Android",
     .version = "1.8.4",
     .skin_name = "Robo Ratchet"},
    {.key = 22,
     .session = 222,
     .slot = 4,
     .ping = 63,
     .platform = 2,
     .input = 4,
     .rank = 77,
     .team = 0,
     .skin = 2,
     .volume = 100,
     .games = 2,
     .wins = 1,
     .flags = OPENRAC_FRONT_ADMIN | OPENRAC_FRONT_READY | OPENRAC_FRONT_CAN_TALK,
     .powers = 0x3F,
     .name = "Qwark",
     .tag = "9A4C",
     .clan = "HERO",
     .where = "Lobby",
     .platform_name = "macOS",
     .version = "1.9.0",
     .skin_name = "Qwark"},
    {.key = 23,
     .session = 223,
     .slot = 5,
     .ping = 245,
     .platform = OPENRAC_FRONT_NO_CARD,
     .rank = 204,
     .team = 1,
     .skin = 1,
     .volume = 100,
     .games = -1,
     .wins = -1,
     .flags = OPENRAC_FRONT_LOADING,
     .download = 42,
     .powers = 0x3F,
     .name = "tyhrranoid",
     .tag = "2F70",
     .where = "Lobby",
     .skin_name = "Tyhrranoid"},
};

static openrac_front_server g_servers[] = {
    {.key = 101,
     .flags = OPENRAC_FRONT_SERVER_HERE | OPENRAC_FRONT_SERVER_OFFICIAL
              | OPENRAC_FRONT_SERVER_FAVOURITE | OPENRAC_FRONT_SERVER_FRIENDS
              | OPENRAC_FRONT_SERVER_VOICE | OPENRAC_FRONT_SERVER_RANKED,
     .players = 86,
     .capacity = 256,
     .games = 14,
     .ping = 18,
     .friends = 3,
     .admins = 2,
     .name = "OpenRAC Europe",
     .region = "Frankfurt",
     .offers = "Siege, CTF, Deathmatch",
     .about =
         "The official server for Europe. Ranked games, voice chat and moderators at every hour."},
    {.key = 102,
     .flags =
         OPENRAC_FRONT_SERVER_OFFICIAL | OPENRAC_FRONT_SERVER_VOICE | OPENRAC_FRONT_SERVER_RANKED,
     .players = 41,
     .capacity = 256,
     .games = 6,
     .ping = 109,
     .friends = 0,
     .admins = 1,
     .name = "OpenRAC America",
     .region = "Montreal",
     .offers = "Siege, CTF, Deathmatch",
     .about = "The official server for the Americas."},
    {.key = 103,
     .flags = OPENRAC_FRONT_SERVER_OWN | OPENRAC_FRONT_SERVER_RECENT | OPENRAC_FRONT_SERVER_FRIENDS,
     .players = 12,
     .capacity = 32,
     .games = 2,
     .ping = 46,
     .friends = 1,
     .admins = -1,
     .name = "Metropolis Nights",
     .region = "Warsaw",
     .offers = "Siege",
     .about = "Long Siege games every evening. Be nice."},
    {.key = 104,
     .flags = OPENRAC_FRONT_SERVER_OWN | OPENRAC_FRONT_SERVER_LOCKED,
     .players = 8,
     .capacity = 16,
     .games = 1,
     .ping = 72,
     .friends = 0,
     .admins = -1,
     .name = "QForce practice",
     .region = "London",
     .offers = "CTF"},
    {.key = 105,
     .flags = OPENRAC_FRONT_SERVER_OWN | OPENRAC_FRONT_SERVER_AWAY | OPENRAC_FRONT_SERVER_RECENT,
     .capacity = 32,
     .ping = -1,
     .admins = -1,
     .name = "Aquatos LAN",
     .region = "",
     .offers = ""},
};

static openrac_front_game g_games[] = {
    {.key = 301,
     .flags = OPENRAC_FRONT_GAME_FRIENDS | OPENRAC_FRONT_GAME_VOICE | OPENRAC_FRONT_GAME_TRUSTED,
     .map = 40,
     .mode = 0,
     .players = 6,
     .most = 8,
     .ping = 24,
     .minutes = 20,
     .seated = 6,
     .name = "Bakisi all night",
     .host = "Skrunch",
     .map_name = "Bakisi Isles",
     .mode_name = "Siege",
     .rules = "All weapons, vehicles",
     .people = {"Skrunch", "Rivet", "Kit", "Plumber", "Zurgo", "Nadiya"}},
    {.key = 302,
     .flags = OPENRAC_FRONT_GAME_LOCKED,
     .map = 41,
     .mode = 1,
     .players = 4,
     .most = 8,
     .ping = 38,
     .minutes = 15,
     .seated = 4,
     .name = "Clan practice",
     .host = "Helga",
     .map_name = "Hoven Gorge",
     .mode_name = "CTF",
     .rules = "Lancer, Flux, Gravity Bomb",
     .people = {"Helga", "Slim", "Sasha", "Al"}},
    {.key = 303,
     .flags = OPENRAC_FRONT_GAME_FULL | OPENRAC_FRONT_GAME_STARTED,
     .map = 42,
     .mode = 2,
     .players = 8,
     .most = 8,
     .ping = 51,
     .minutes = 10,
     .seated = 8,
     .name = "Deathmatch 24/7",
     .host = "Qwark",
     .map_name = "Outpost X12",
     .mode_name = "Deathmatch",
     .rules = "All weapons",
     .people = {"Qwark", "Scorpio", "Lawrence", "Courtney", "Max", "Otto", "Emperor", "Vox"}},
    {.key = 304,
     .flags = OPENRAC_FRONT_GAME_KEYS,
     .map = 43,
     .mode = 0,
     .players = 2,
     .most = 6,
     .ping = 96,
     .minutes = 30,
     .seated = 2,
     .name = "Keyboard only",
     .host = "mouse_main",
     .map_name = "Korgon Outpost",
     .mode_name = "Siege",
     .rules = "All weapons, no vehicles",
     .people = {"mouse_main", "Żaneta"}},
    {.key = 305,
     .flags = OPENRAC_FRONT_GAME_REFUSED,
     .map = 44,
     .mode = 2,
     .players = 5,
     .most = 12,
     .ping = 188,
     .minutes = 0,
     .seated = 5,
     .name = "Metropolis free for all",
     .reason = "Ping too high.",
     .host = "Ace",
     .map_name = "Metropolis",
     .mode_name = "Deathmatch",
     .rules = "Snipers",
     .people = {"Ace", "Hardlight", "Shellshock", "Juanita", "Dan"}},
};

static openrac_front_room g_rooms[] = {
    {.id = 1, .players = 34, .most = 64, .here = 1, .name = "General"},
    {.id = 2, .players = 12, .most = 64, .name = "Looking for a game"},
    {.id = 3, .players = 7, .most = 64, .name = "Polski"},
    {.id = 4, .players = 0, .most = 64, .name = "Tournaments"},
};

static openrac_front_fact g_facts[] = {
    {0, "OVERALL", ""},
    {0, "Games played", "412"},
    {0, "Wins", "231"},
    {0, "Kills", "3904"},
    {0, "Deaths", "3120"},
    {0, "Time played", "96 h"},
    {0, "SIEGE", ""},
    {0, "Wins", "140"},
    {0, "Nodes taken", "812"},
    {0, "Base damage", "96"},
    {1, "N60 STORM", ""},
    {1, "Kills", "820"},
    {1, "Deaths", "610"},
    {1, "BLITZ CANNON", ""},
    {1, "Kills", "744"},
    {1, "Deaths", "502"},
};

static const char* g_reasons[] =
    {"Cheating", "Harassment or hate", "Offensive name", "Spam", "Something else"};

static openrac_front_board g_boards[] = {{0, "OVERALL", 0}, {1, "SIEGE", 0}, {4, "CLANS", 1}};

static const openrac_front_rank RANKS[] = {
    {1, 1, 0, "Helga", "QFRC", "2140", "512 - 201"},
    {2, 2, 0, "Ace", "HERO", "2091", "498 - 240"},
    {3, 3, OPENRAC_FRONT_IS_FRIEND, "Skrunch", "QFRC", "1988", "402 - 233"},
    {4, 4, 0, "Zurgo", "", "1902", "377 - 251"},
    {5, 31, OPENRAC_FRONT_SELF, "Veradictus", "QFRC", "1540", "231 - 181"},
};

static openrac_front_result g_results[] = {
    {.team = 0, .won = 1, .cells = {"24", "9", "3", "2"}},
    {.team = 0, .won = 1, .cells = {"18", "12", "5", "1"}},
    {.team = 0, .won = 1, .cells = {"11", "14", "2", "0"}},
    {.team = 1, .cells = {"20", "15", "1", "0"}},
    {.team = 1, .cells = {"12", "17", "0", "0"}},
    {.team = 1, .cells = {"4", "21", "0", "0"}},
};
static const int RESULT_PEOPLE[] = {0, 1, 4, 2, 5, 3};

/* The rules LOADING names, by the game's own texts: the vehicles, the nodes, the base defences and the
 * players' names. */
static const int TERM_TEXTS[] = {0xF41, 0x1628, 0x17F0, 0x1642};
static openrac_front_fact g_terms[1 + COUNT(TERM_TEXTS)];

static const char* g_fact_pages[] = {"OVERVIEW", "WEAPONS"};
static const char* g_heads[] = {"column|KILLS", "column|DEATHS", "column|NODES", "column|SUICIDES"};
static const char* const SKINS[] = {
    "Ratchet", "Robo Ratchet", "Skrunch", "Dr. Nefarious", "Qwark", "Tyhrranoid", "Snowman", "Bunny"
};
static const int32_t SKIN_IDS[] = {0, 1, 2, 3, 4, 5, 6, 7};

/* Adds a line to the talk, over the oldest once it is full. */
static void add_line(
    int kind, uint32_t flags, int32_t session, int team, const char* name, const char* text
) {
    if (g_line_count == LINES_MOST) {
        memmove(g_lines, g_lines + 1, sizeof g_lines - sizeof g_lines[0]);
        g_line_count--;
    }

    openrac_front_line* line = &g_lines[g_line_count++];

    memset(line, 0, sizeof *line);
    line->id = ++g_line_id;
    line->kind = kind;
    line->flags = flags;
    line->session = session;
    line->team = team;
    snprintf(line->name, sizeof line->name, "%s", name);
    snprintf(line->text, sizeof line->text, "%s", text);
}

/* Puts `text`, words of the game's between ", ", in the game's language, each word on its own. */
static void say_list(char* text, size_t size) {
    char rest[256];
    char* next = rest;

    rac3_front_copy(rest, sizeof rest, text);
    text[0] = 0;

    while (next != NULL) {
        char word[64];
        char* end = strstr(next, ", ");

        if (end != NULL) {
            *end = 0;
        }

        /* A rule after the first is known by its comma too (", vehicles"). */
        const size_t used = strlen(text);

        snprintf(word, sizeof word, ", %s", next);
        const char* said = openrac_say(word);

        if (used == 0) {
            rac3_front_copy(text, size, openrac_say(next));
        } else if (strcmp(said, word) != 0) {
            rac3_front_copy(text + used, size - used, said);
        } else {
            snprintf(text + used, size - used, ", %s", openrac_say(next));
        }

        next = end != NULL ? end + 2 : NULL;
    }
}

/* Puts what the game would say of `count` people in its language. */
static void say_people(openrac_front_person* people, int count) {
    for (int n = 0; n < count; n++) {
        char seen[sizeof people[n].seen];

        say_list(people[n].where, sizeof people[n].where);
        openrac_say_with(seen, sizeof seen, people[n].seen, (const char* const[]){"3", NULL});
        rac3_front_copy(people[n].seen, sizeof people[n].seen, seen);
    }
}

/* Puts each of the `count` texts in the game's language. */
static void say_texts(const char** texts, int count) {
    for (int n = 0; n < count; n++) {
        texts[n] = openrac_say(texts[n]);
    }
}

/* Puts the made-up server's lists in the game's language, once. */
static void say_all(void) {
    say_people(g_friends, COUNT(g_friends));
    say_people(g_people, COUNT(g_people));

    for (int n = 0; n < COUNT(g_servers); n++) {
        say_list(g_servers[n].offers, sizeof g_servers[n].offers);
    }

    for (int n = 0; n < COUNT(g_games); n++) {
        openrac_front_game* game = &g_games[n];

        say_list(game->map_name, sizeof game->map_name);
        say_list(game->mode_name, sizeof game->mode_name);
        say_list(game->rules, sizeof game->rules);
        say_list(game->reason, sizeof game->reason);
    }

    for (int n = 0; n < COUNT(g_boards); n++) {
        g_boards[n].name = openrac_say(g_boards[n].name);
    }

    for (int n = 0; n < COUNT(g_facts); n++) {
        say_list(g_facts[n].label, sizeof g_facts[n].label);
    }

    for (int n = 0; n < COUNT(TERM_TEXTS); n++) {
        rac3_front_text(g_terms[1 + n].label, sizeof g_terms[1 + n].label, TERM_TEXTS[n]);
    }

    rac3_front_copy(g_terms[0].label, sizeof g_terms[0].label, openrac_say("Time limit"));
    openrac_say_count(
        g_terms[0].value, sizeof g_terms[0].value, 20, "{0} minute", "{0} minutes", NULL
    );
    say_texts(g_reasons, COUNT(g_reasons));
    say_texts(g_fact_pages, COUNT(g_fact_pages));
    say_texts(g_heads, COUNT(g_heads));
}

/* ---- A server's rules ---- */

#define RULES_SHORT "Respect other players. No cheating or harassment."
#define PRIVACY_SHORT                                                                              \
    "The operator sees your IP address, public player identity and game traffic. Ask the "         \
    "operator "                                                                                    \
    "about retention and deletion."
#define RULES_LONG                                                                                 \
    "1. Be kind. No insults, no hate and no threats, in chat, in voice or in a name. 2. Play "     \
    "fair. "                                                                                       \
    "No cheats, no changed game files and no use of bugs that stop a match. 3. Do not leave a "    \
    "ranked match before it ends. After three you wait 30 minutes. 4. Voice is for the match. No " \
    "music and no open microphone with noise. 5. Teams of friends are fine, but do not wreck "     \
    "somebody else's match together. 6. One player, one account. A second account to get around "  \
    "a ban is banned too. 7. Admins decide. Ask about a ban by mail, not in the lobby. 8. No "     \
    "advertising and no links to other communities. 9. Streams and videos are welcome. Do not "    \
    "show private messages in them. 10. These rules may change. The game shows you the new ones "  \
    "before you play again."
#define PRIVACY_LONG                                                                               \
    "We keep your IP address for 14 days to stop attacks, and your public player identity, name "  \
    "and results for as long as you play here. Chat is kept for 7 days so that admins can read "   \
    "what was reported. We do not record voice and we do not sell or share anything. The server "  \
    "stands in Metropolis, Kerwan. Write to privacy@example.org to see what we have about you or " \
    "to have it deleted; we answer within 30 days."

static openrac_front_rules g_rules;
static int g_rules_frames; /* until the made-up server answers */

/* Shows the rules `rules` after a moment, as a server would. */
static void show_rules(const char* name, const char* address, const char* rules, int review) {
    static uint32_t id;

    memset(&g_rules, 0, sizeof g_rules);
    g_rules.id = ++id;
    g_rules.state = OPENRAC_FRONT_RULES_LOADING;
    g_rules.review = review;
    g_rules.rules = rules;
    g_rules.privacy = strcmp(rules, RULES_LONG) == 0 ? PRIVACY_LONG : PRIVACY_SHORT;
    snprintf(g_rules.server, sizeof g_rules.server, "%s", name);
    snprintf(g_rules.address, sizeof g_rules.address, "%s", address);
    g_rules_frames = 40;
}

/* Opens the rules the variable names. */
static void start_rules(const char* wanted) {
    if (strncmp(wanted, "rules", 5) != 0) {
        return;
    }

    const int is_long = strcmp(wanted, "rules-long") == 0;

    show_rules(
        is_long ? "Metropolis Nights" : "OpenRAC server",
        "play.example.org:7770",
        is_long ? RULES_LONG : RULES_SHORT,
        0
    );
    g_rules.official = !is_long;
    g_rules.changed = strcmp(wanted, "rules-changed") == 0;
    g_rules_frames = strcmp(wanted, "rules-failed") == 0 ? -40 : g_rules_frames;
    g_stage = strcmp(wanted, "rules-first") == 0 ? OPENRAC_FRONT_STAGE_NONE : g_stage;
}

static void fill_rules(openrac_front_state* state) {
    if (g_rules_frames != 0 && g_rules.id != 0) {
        const int failed = g_rules_frames < 0;

        g_rules_frames += failed ? 1 : -1;

        if (g_rules_frames == 0) {
            g_rules.state = failed ? OPENRAC_FRONT_RULES_FAILED : OPENRAC_FRONT_RULES_READY;
        }
    }

    state->rules = g_rules;
}

/* Shows the rules of the server `key` in the list. */
static void show_server_rules(uint64_t key, int review) {
    for (int n = 0; n < COUNT(g_servers); n++) {
        if (g_servers[n].key == key) {
            show_rules(g_servers[n].name, "play.example.org:7770", RULES_LONG, review);
        }
    }
}

/* Starts on the screen the variable names. */
static void start(const char* wanted) {
    static const struct {
        const char* name;
        int stage, screen;
    } SCREENS[] = {
        {"online", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_ONLINE},
        {"servers", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_SERVERS},
        {"find", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_FIND},
        {"create", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_CREATE},
        {"lobby", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_LOBBY},
        {"staging", OPENRAC_FRONT_STAGE_ROOM, OPENRAC_FRONT_CLOSED},
        {"staging-map", OPENRAC_FRONT_STAGE_ROOM, OPENRAC_FRONT_CLOSED},
        {"loading", OPENRAC_FRONT_STAGE_LOADING, OPENRAC_FRONT_CLOSED},
        {"results", OPENRAC_FRONT_STAGE_RESULTS, OPENRAC_FRONT_CLOSED},
        {"friends", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_FRIENDS},
        {"clan", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_CLAN},
        {"stats", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_STATS},
        {"settings", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_SETTINGS},
        {"page", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_PAGE},
    };

    g_stage = OPENRAC_FRONT_STAGE_MENU;
    say_all();

    for (int n = 0; n < COUNT(SCREENS); n++) {
        if (strcmp(wanted, SCREENS[n].name) == 0) {
            g_stage = SCREENS[n].stage;
            g_searching = 0;

            if (SCREENS[n].screen > OPENRAC_FRONT_ONLINE) {
                openrac_front_open(SCREENS[n].screen);
            }
        }
    }

    g_map_wait = strcmp(wanted, "staging-map") == 0;
    start_rules(wanted);
    add_line(OPENRAC_FRONT_LINE_SYSTEM, 0, 0, -1, "", "Małgosia");
    add_line(
        OPENRAC_FRONT_LINE_CHAT, OPENRAC_FRONT_IS_FRIEND, 211, 0, "Skrunch", "one more on Bakisi?"
    );
    add_line(
        OPENRAC_FRONT_LINE_CHAT, 0, 221, 1, "Guest 4471", "first time here, how do I take a node?"
    );
    add_line(
        OPENRAC_FRONT_LINE_CHAT,
        OPENRAC_FRONT_ADMIN,
        222,
        0,
        "Qwark",
        "stand on it with your wrench out, and shoot the turrets first or they will send you back "
        "to your base every time"
    );
    add_line(
        OPENRAC_FRONT_LINE_WHISPER,
        OPENRAC_FRONT_IS_FRIEND,
        212,
        1,
        "Małgosia",
        "zagramy razem w drużynie?"
    );
    add_line(
        OPENRAC_FRONT_LINE_CHAT, OPENRAC_FRONT_SELF, 201, 0, "Veradictus", "yes, starting it now"
    );
}

int rac3_front_demo(openrac_front_state* state) {
    static int started;
    const char* wanted = openrac_env_string("OPENRAC_RAC3_FRONT_DEMO");

    if (wanted == NULL || wanted[0] == 0) {
        return 0;
    }

    memset(state, 0, sizeof *state);

    /* The front end follows the stage first: a screen can only be opened over the online menu. */
    if (started < 2) {
        started++;

        if (started == 2) {
            start(wanted);
        }
    }

    g_frames++;
    g_searching -= g_searching > 0;
    state->stage = started < 2 ? OPENRAC_FRONT_STAGE_MENU : g_stage;
    state->can_chat = state->can_talk = state->social = 1;
    state->searching = g_searching > 0;
    state->filtered = 3;
    state->me = g_people[0];
    state->me.games = 412;
    state->me.wins = 231;
    state->losses = 181;
    state->ladder_size = 1284;

    openrac_front_link* link = &state->link;

    link->ping = 18;
    link->loss = 0;
    link->udp = link->secure = 1;
    link->players = 86;
    link->games = 14;
    link->friend_games = 2;
    snprintf(link->server, sizeof link->server, "OpenRAC Europe");
    snprintf(link->region, sizeof link->region, "Frankfurt");
    snprintf(link->fingerprint, sizeof link->fingerprint, "A4:19:7C:02");

    openrac_front_match* match = &state->match;

    match->host = match->can_start = match->can_ready = match->team_play = 1;
    match->teams = 2;
    match->most = 8;
    match->players = COUNT(g_people);
    match->ready = 3 + g_ready;
    match->countdown = g_countdown < 0 ? -1 : (g_countdown + 59) / 60;
    match->map = 40;
    match->map_wait = g_map_wait ? OPENRAC_FRONT_MAP_OWN : OPENRAC_FRONT_MAP_OTHERS;
    match->download = 87;
    match->minutes = 20;
    snprintf(match->name, sizeof match->name, "Bakisi all night");
    rac3_front_copy(match->map_name, sizeof match->map_name, rac3_front_map_name(0));
    rac3_front_copy(match->mode_name, sizeof match->mode_name, rac3_front_mode_name(0, 1));
    rac3_front_copy(match->rules, sizeof match->rules, g_games[0].rules);
    rac3_front_copy(match->voice, sizeof match->voice, openrac_say("Team only"));
    snprintf(match->host_name, sizeof match->host_name, "Veradictus");
    rac3_front_copy(match->team_names[0], sizeof match->team_names[0], openrac_say("Blue"));
    rac3_front_copy(match->team_names[1], sizeof match->team_names[1], openrac_say("Red"));

    /* The host's countdown runs out into the results, and those lead back to the room. */
    if (g_countdown > 0 && --g_countdown == 0) {
        g_countdown = -1;
        g_stage = OPENRAC_FRONT_STAGE_RESULTS;
    }

    g_people[0].flags &= ~(uint32_t)OPENRAC_FRONT_READY;
    g_people[0].flags |= g_ready ? OPENRAC_FRONT_READY : 0;
    g_people[1].flags &= ~(uint32_t)OPENRAC_FRONT_TALKING;
    g_people[1].flags |= g_frames / 90 % 2 ? OPENRAC_FRONT_TALKING : 0;

    for (int n = 0; n < COUNT(g_results); n++) {
        g_results[n].person = g_people[RESULT_PEOPLE[n]];
    }

    snprintf(
        state->motd,
        sizeof state->motd,
        "Welcome to OpenRAC Europe. Saturday 20:00: Siege cup, sign up in Tournaments. Play fair "
        "and be nice to new players."
    );
    state->friends = g_friends;
    state->friend_count = COUNT(g_friends);
    state->servers = g_servers;
    state->server_count = COUNT(g_servers);
    state->games = g_games;
    state->game_count = state->searching ? 0 : COUNT(g_games);
    rac3_front_fill_filters(state);
    fill_rules(state);
    state->rooms = g_rooms;
    state->room_count = COUNT(g_rooms);
    state->people = g_people;
    state->people_count = COUNT(g_people);
    state->recent = g_people + 2;
    state->recent_count = 4;
    state->blocked = g_people + 5;
    state->blocked_count = 1;
    state->clan = g_friends;
    state->clan_count = 4;
    snprintf(state->clan_name, sizeof state->clan_name, "Q Force");
    snprintf(state->clan_tag, sizeof state->clan_tag, "QFRC");
    snprintf(
        state->clan_message,
        sizeof state->clan_message,
        "Practice on Thursday, 19:00. Bring a microphone."
    );
    state->clan_leader = 1;
    state->lines = g_lines;
    state->line_count = g_line_count;
    rac3_front_fill_create(state);
    rac3_front_fill_settings(state);
    state->facts = g_facts;
    state->fact_count = COUNT(g_facts);
    state->fact_pages = g_fact_pages;
    state->fact_page_count = COUNT(g_fact_pages);
    state->ranks = RANKS;
    state->rank_count = COUNT(RANKS);
    state->boards = g_boards;
    state->board_count = COUNT(g_boards);
    state->results = g_results;
    state->result_count = COUNT(g_results);

    for (int n = 0; n < COUNT(g_heads); n++) {
        state->result_heads[n] = g_heads[n];
    }

    openrac_say_with(
        state->result_title,
        sizeof state->result_title,
        "{0} team wins",
        (const char* const[]){match->team_names[0], NULL}
    );
    state->skins = SKINS;
    state->skin_ids = SKIN_IDS;
    state->skin_count = COUNT(SKINS);
    state->result_icons = 1;
    state->reasons = g_reasons;
    state->reason_count = COUNT(g_reasons);
    snprintf(state->report_issuer, sizeof state->report_issuer, "OpenRAC");

    for (int n = 0; n < COUNT(state->quick); n++) {
        state->quick[n] = openrac_online.quick[n];
    }

    rac3_front_copy(
        state->goal,
        sizeof state->goal,
        openrac_say("Destroy the other team's base. Nodes bring your team closer to it.")
    );
    state->terms = g_terms;
    state->term_count = COUNT(g_terms);
    state->weapon_count = COUNT(state->weapon_pictures);
    state->weapons_on = 0xDF;

    for (int n = 0; n < state->weapon_count; n++) {
        state->weapon_pictures[n] = RAC3_FRONT_TEXTURE + 0x24 + n;
    }

    /* CREATE GAME shows the map of the game being made. */
    if (openrac_front_screen() != OPENRAC_FRONT_CREATE) {
        state->map_picture = RAC3_FRONT_MAP_PHOTO + g_shown_map;
        state->map_plan = RAC3_FRONT_MAP_PLAN + g_shown_map;
    }

    return 1;
}

void rac3_front_demo_command(const openrac_front_command* command) {
    switch (command->kind) {
        case OPENRAC_FRONT_DO_SHOW_MAP:
            for (int n = 0; n < COUNT(g_games); n++) {
                g_shown_map =
                    g_games[n].key == command->key ? g_games[n].map - FIRST_MAP : g_shown_map;
            }

            break;
        case OPENRAC_FRONT_DO_ANSWER_RULES:
            memset(&g_rules, 0, sizeof g_rules);
            g_stage = g_stage == OPENRAC_FRONT_STAGE_NONE ? OPENRAC_FRONT_STAGE_MENU : g_stage;
            break;
        case OPENRAC_FRONT_DO_SHOW_RULES:
        case OPENRAC_FRONT_DO_CONNECT:
            show_server_rules(command->key, command->kind == OPENRAC_FRONT_DO_SHOW_RULES);
            break;
        case OPENRAC_FRONT_DO_ADD_SERVER:
            show_rules(command->text, command->text, RULES_SHORT, 0);
            break;
        case OPENRAC_FRONT_DO_REFRESH:
            g_searching = 40;
            break;
        case OPENRAC_FRONT_DO_CREATE_STEP:
            rac3_front_create_step(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_CREATE_TEXT:
            rac3_front_create_text(command->id, command->text);
            break;
        case OPENRAC_FRONT_DO_FILTER:
            rac3_front_filter(command->id, command->value);
            break;
        case OPENRAC_FRONT_DO_SETTING:
        case OPENRAC_FRONT_DO_SETTING_TEXT:
            rac3_front_settings_command(command);
            break;
        case OPENRAC_FRONT_DO_JOIN_GAME:
        case OPENRAC_FRONT_DO_CREATE_GAME:
        case OPENRAC_FRONT_DO_QUICK_MATCH:
        case OPENRAC_FRONT_DO_JOIN_PERSON:
            g_stage = OPENRAC_FRONT_STAGE_ROOM;
            break;
        case OPENRAC_FRONT_DO_READY:
            if (g_stage == OPENRAC_FRONT_STAGE_RESULTS) {
                g_stage = OPENRAC_FRONT_STAGE_ROOM;
            } else {
                g_ready = !g_ready;
            }

            break;
        case OPENRAC_FRONT_DO_START:
            g_countdown = g_countdown < 0 ? 5 * 60 : -1;
            break;
        case OPENRAC_FRONT_DO_LEAVE_GAME:
            g_countdown = -1;
            g_stage = OPENRAC_FRONT_STAGE_MENU;
            break;
        case OPENRAC_FRONT_DO_TEAM:
            g_people[0].team = command->value;
            break;
        case OPENRAC_FRONT_DO_SKIN:
            for (int n = 0; n < COUNT(SKINS); n++) {
                if (SKIN_IDS[n] == command->value) {
                    g_people[0].skin = command->value;
                    snprintf(g_people[0].skin_name, sizeof g_people[0].skin_name, "%s", SKINS[n]);
                }
            }

            break;
        case OPENRAC_FRONT_DO_SAY:
            add_line(
                command->id ? OPENRAC_FRONT_LINE_TEAM : OPENRAC_FRONT_LINE_CHAT,
                OPENRAC_FRONT_SELF,
                201,
                g_people[0].team,
                "Veradictus",
                command->text
            );
            break;
        case OPENRAC_FRONT_DO_WHISPER:
            add_line(
                OPENRAC_FRONT_LINE_WHISPER_SENT,
                OPENRAC_FRONT_SELF,
                201,
                0,
                "Veradictus",
                command->text
            );
            break;
        case OPENRAC_FRONT_DO_ROOM:
            for (int n = 0; n < COUNT(g_rooms); n++) {
                g_rooms[n].here = g_rooms[n].id == command->id;
            }

            break;
        case OPENRAC_FRONT_DO_FAVOURITE:
            for (int n = 0; n < COUNT(g_servers); n++) {
                if (g_servers[n].key == command->key) {
                    g_servers[n].flags &= ~(uint32_t)OPENRAC_FRONT_SERVER_FAVOURITE;
                    g_servers[n].flags |= command->value ? OPENRAC_FRONT_SERVER_FAVOURITE : 0;
                }
            }

            break;
        default:
            break;
    }
}
