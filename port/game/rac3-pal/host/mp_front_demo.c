/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * TEST ONLY, off unless OPENRAC_RAC3_FRONT_DEMO=SCREEN is set: a made-up server for the online
 * front end, so every screen can be tried and photographed without one. SCREEN is the screen to
 * start on (online, servers, find, create, lobby, staging, results, friends, clan, stats,
 * settings). The commands work on the made-up data: rooms fill, chat answers, options step. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mp_front.h"
#include "openrac/host_env.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))
#define LINES_MOST 48
/* The level of the first multiplayer map. */
#define FIRST_MAP 40

static int g_stage;
static int g_ready;
static int g_countdown = -1;
static int g_frames;
static int g_shown_map; /* on the game list */
static int g_new_map;   /* a new game's */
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
     .seen = "2 days ago"},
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
     .seen = "3 weeks ago"},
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
     .seen = "now"},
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
     .flags = OPENRAC_FRONT_SERVER_RECENT | OPENRAC_FRONT_SERVER_FRIENDS,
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
     .flags = OPENRAC_FRONT_SERVER_LOCKED,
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
     .flags = OPENRAC_FRONT_SERVER_AWAY | OPENRAC_FRONT_SERVER_RECENT,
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
     .rules = "All weapons, vehicles on",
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
     .mode_name = "Capture the Flag",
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
     .reason = "Your ping is above its limit",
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

enum {
    CREATE_NAME = 1,
    CREATE_MAP,
    CREATE_MODE,
    CREATE_TIME,
    CREATE_PLAYERS,
    CREATE_PASSWORD,
    CREATE_VOICE,
    CREATE_FRIENDS,
    CREATE_VEHICLES,
    CREATE_LANCER,
};

static openrac_front_option g_create[] = {
    {.id = 100, .kind = OPENRAC_FRONT_OPTION_HEADING, .page = 0, .enabled = 1, .label = "GAME"},
    {.id = CREATE_NAME,
     .kind = OPENRAC_FRONT_OPTION_TEXT,
     .page = 0,
     .enabled = 1,
     .most = 24,
     .label = "NAME:",
     .value = "Veradictus's game",
     .help = "What the game is called in the list."},
    {.id = CREATE_MAP,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 0,
     .enabled = 1,
     .label = "MAP:",
     .value = "Bakisi Isles",
     .help = "Where the game is played."},
    {.id = CREATE_MODE,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 0,
     .enabled = 1,
     .label = "MODE:",
     .value = "Siege",
     .help = "Siege: destroy the other team's base."},
    {.id = CREATE_TIME,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 0,
     .enabled = 1,
     .label = "TIME LIMIT:",
     .value = "20 minutes",
     .help = "The game ends after this long."},
    {.id = CREATE_PLAYERS,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 0,
     .enabled = 1,
     .label = "PLAYERS:",
     .value = "8",
     .help = "How many players fit in."},
    {.id = 101,
     .kind = OPENRAC_FRONT_OPTION_HEADING,
     .page = 0,
     .enabled = 1,
     .label = "WHO MAY JOIN"},
    {.id = CREATE_PASSWORD,
     .kind = OPENRAC_FRONT_OPTION_SECRET,
     .page = 0,
     .enabled = 1,
     .most = 16,
     .label = "PASSWORD:",
     .value = "",
     .help = "Only players who know it can join. Empty for none."},
    {.id = CREATE_VOICE,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 0,
     .enabled = 1,
     .on = 1,
     .label = "VOICE CHAT",
     .help = "Players can talk to each other."},
    {.id = CREATE_FRIENDS,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 0,
     .enabled = 1,
     .label = "FRIENDS ONLY",
     .help = "Only your friends see the game."},
    {.id = CREATE_LANCER,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 1,
     .label = "N60 STORM"},
    {.id = 21,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 1,
     .label = "BLITZ GUN"},
    {.id = 22,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 1,
     .label = "FLUX RIFLE"},
    {.id = 23,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 1,
     .label = "ROCKET TUBE"},
    {.id = 24,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 0,
     .label = "GRAVITY BOMB"},
    {.id = 25,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 1,
     .label = "LAVA GUN"},
    {.id = CREATE_VEHICLES,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 2,
     .enabled = 1,
     .on = 1,
     .label = "VEHICLES",
     .help = "Turbosliders and hovercrafts on the map."},
    {.id = 31,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 2,
     .enabled = 1,
     .on = 1,
     .label = "PLAYER NAMES",
     .help = "Names over the other players' heads."},
    {.id = 32,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 2,
     .enabled = 0,
     .on = 0,
     .label = "NODES",
     .help = "Only Siege has nodes."},
};

static openrac_front_option g_filters[] = {
    {.id = 1, .kind = OPENRAC_FRONT_OPTION_CHOICE, .enabled = 1, .label = "MAP:", .value = "Any"},
    {.id = 2,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .enabled = 1,
     .label = "HIGHEST PING:",
     .value = "Any"},
    {.id = 3, .kind = OPENRAC_FRONT_OPTION_CHOICE, .enabled = 1, .label = "INPUT:", .value = "All"},
    {.id = 4, .kind = OPENRAC_FRONT_OPTION_TOGGLE, .enabled = 1, .label = "WITH FRIENDS ONLY"},
    {.id = 5, .kind = OPENRAC_FRONT_OPTION_TOGGLE, .enabled = 1, .label = "WITH VOICE CHAT"},
    {.id = 6, .kind = OPENRAC_FRONT_OPTION_TOGGLE, .enabled = 1, .label = "TRUSTED PLAYERS ONLY"},
    {.id = 7,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .enabled = 1,
     .label = "HIDE GAMES WITH A PASSWORD"},
    {.id = 8,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .enabled = 1,
     .on = 1,
     .label = "HIDE FULL GAMES"},
};

static openrac_front_option g_settings[] = {
    {.id = 1, .kind = OPENRAC_FRONT_OPTION_HEADING, .page = 0, .enabled = 1, .label = "VOICE CHAT"},
    {.id = 2,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 0,
     .enabled = 1,
     .on = 1,
     .label = "VOICE CHAT",
     .help = "Hear the other players and talk to them."},
    {.id = 3,
     .kind = OPENRAC_FRONT_OPTION_SLIDER,
     .page = 0,
     .enabled = 1,
     .share = 0.7f,
     .step = 0.05f,
     .label = "VOICE VOLUME",
     .value = "70%",
     .help = "How loud the other players are."},
    {.id = 4,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 0,
     .enabled = 1,
     .label = "MICROPHONE:",
     .value = "Built-in microphone"},
    {.id = 5,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 0,
     .enabled = 1,
     .on = 1,
     .label = "PUSH TO TALK",
     .help = "Hold L2 to talk. Off: the microphone opens when you speak."},
    {.id = 6,
     .kind = OPENRAC_FRONT_OPTION_HEADING,
     .page = 1,
     .enabled = 1,
     .label = "WHO CAN REACH YOU"},
    {.id = 7,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 1,
     .enabled = 1,
     .label = "WHISPERS FROM:",
     .value = "Everyone"},
    {.id = 8,
     .kind = OPENRAC_FRONT_OPTION_CHOICE,
     .page = 1,
     .enabled = 1,
     .label = "INVITATIONS FROM:",
     .value = "Friends"},
    {.id = 9,
     .kind = OPENRAC_FRONT_OPTION_TOGGLE,
     .page = 1,
     .enabled = 1,
     .on = 0,
     .label = "HIDE PLATFORM",
     .help = "Others do not see what you play on."},
};

static const openrac_front_fact FACTS[] = {
    {0, "TOTALS", ""},
    {0, "Games played", "412"},
    {0, "Wins", "231"},
    {0, "Losses", "181"},
    {0, "Kills", "3,904"},
    {0, "Deaths", "3,120"},
    {0, "Time played", "96 h"},
    {0, "SIEGE", ""},
    {0, "Wins", "140"},
    {0, "Nodes taken", "812"},
    {0, "Bases destroyed", "96"},
    {1, "N60 STORM", ""},
    {1, "Kills", "820"},
    {1, "Deaths", "610"},
    {1, "BLITZ GUN", ""},
    {1, "Kills", "744"},
    {1, "Deaths", "502"},
};

static const char* const REASONS[] =
    {"Cheating", "Harassment or hate", "Offensive name", "Spam", "Something else"};

static const openrac_front_board BOARDS[] = {{0, "OVERALL", 0}, {1, "SIEGE", 0}, {4, "CLANS", 1}};

static const openrac_front_rank RANKS[] = {
    {1, 1, 0, "Helga", "QFRC", "2,140", "512 - 201"},
    {2, 2, 0, "Ace", "HERO", "2,091", "498 - 240"},
    {3, 3, OPENRAC_FRONT_IS_FRIEND, "Skrunch", "QFRC", "1,988", "402 - 233"},
    {4, 4, 0, "Zurgo", "", "1,902", "377 - 251"},
    {5, 31, OPENRAC_FRONT_SELF, "Veradictus", "QFRC", "1,540", "231 - 181"},
};

static openrac_front_result g_results[] = {
    {.team = 0, .won = 1, .cells = {"24", "9", "3", "2", "1,240"}},
    {.team = 0, .won = 1, .cells = {"18", "12", "5", "1", "1,010"}},
    {.team = 0, .won = 1, .cells = {"11", "14", "2", "0", "640"}},
    {.team = 1, .cells = {"20", "15", "1", "0", "905"}},
    {.team = 1, .cells = {"12", "17", "0", "0", "520"}},
    {.team = 1, .cells = {"4", "21", "0", "0", "180"}},
};
static const int RESULT_PEOPLE[] = {0, 1, 4, 2, 5, 3};

static const openrac_front_fact TERMS[] = {
    {0, "Base defences", "On"},
    {0, "Time limit", "20 minutes"},
    {0, "Vehicles are on", ""},
    {0, "Friendly fire is off", ""},
    {0, "Nodes can be hacked", ""},
};

static const char* const CREATE_PAGES[] = {"RULES", "WEAPONS", "ADVANCED"};
static const char* const SETTING_PAGES[] = {"VOICE", "PRIVACY"};
static const char* const FACT_PAGES[] = {"OVERVIEW", "WEAPONS"};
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
        {"loading", OPENRAC_FRONT_STAGE_LOADING, OPENRAC_FRONT_CLOSED},
        {"results", OPENRAC_FRONT_STAGE_RESULTS, OPENRAC_FRONT_CLOSED},
        {"friends", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_FRIENDS},
        {"clan", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_CLAN},
        {"stats", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_STATS},
        {"settings", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_SETTINGS},
        {"page", OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_PAGE},
    };

    g_stage = OPENRAC_FRONT_STAGE_MENU;

    for (int n = 0; n < COUNT(SCREENS); n++) {
        if (strcmp(wanted, SCREENS[n].name) == 0) {
            g_stage = SCREENS[n].stage;
            g_searching = 0;
            if (SCREENS[n].screen > OPENRAC_FRONT_ONLINE) {
                openrac_front_open(SCREENS[n].screen);
            }
        }
    }

    add_line(OPENRAC_FRONT_LINE_SYSTEM, 0, 0, -1, "", "Małgosia came in.");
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
    match->minutes = 20;
    snprintf(match->name, sizeof match->name, "Bakisi all night");
    snprintf(match->map_name, sizeof match->map_name, "Bakisi Isles");
    snprintf(match->mode_name, sizeof match->mode_name, "Siege");
    snprintf(match->rules, sizeof match->rules, "All weapons, vehicles on");
    snprintf(match->voice, sizeof match->voice, "Team");
    snprintf(match->host_name, sizeof match->host_name, "Veradictus");
    snprintf(match->team_names[0], sizeof match->team_names[0], "Blue");
    snprintf(match->team_names[1], sizeof match->team_names[1], "Red");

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
    state->filters = g_filters;
    state->filter_count = COUNT(g_filters);
    state->filters_on = 1;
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
    state->create = g_create;
    state->create_count = COUNT(g_create);
    state->create_pages = CREATE_PAGES;
    state->create_page_count = COUNT(CREATE_PAGES);
    state->settings = g_settings;
    state->setting_count = COUNT(g_settings);
    state->setting_pages = SETTING_PAGES;
    state->setting_page_count = COUNT(SETTING_PAGES);
    state->facts = FACTS;
    state->fact_count = COUNT(FACTS);
    state->fact_pages = FACT_PAGES;
    state->fact_page_count = COUNT(FACT_PAGES);
    state->ranks = RANKS;
    state->rank_count = COUNT(RANKS);
    state->boards = BOARDS;
    state->board_count = COUNT(BOARDS);
    state->results = g_results;
    state->result_count = COUNT(g_results);
    state->result_heads[0] = "KILLS";
    state->result_heads[1] = "DEATHS";
    state->result_heads[2] = "NODES";
    state->result_heads[3] = "BASES";
    state->result_heads[4] = "POINTS";
    snprintf(state->result_title, sizeof state->result_title, "Blue team wins");
    state->skins = SKINS;
    state->skin_ids = SKIN_IDS;
    state->skin_count = COUNT(SKINS);
    state->result_icons = 1;
    state->reasons = REASONS;
    state->reason_count = COUNT(REASONS);
    snprintf(state->report_issuer, sizeof state->report_issuer, "OpenRAC");
    state->quick[0] = "Follow me";
    state->quick[1] = "Defend the base";
    state->quick[2] = "Attack";
    state->quick[3] = "Need help";
    state->quick[4] = "Good game";

    snprintf(
        state->goal,
        sizeof state->goal,
        "Take the nodes on the way to the enemy's base, then break through its defences and "
        "destroy "
        "its core. The team that holds more nodes sends stronger troops."
    );
    state->terms = TERMS;
    state->term_count = COUNT(TERMS);
    state->weapon_count = COUNT(state->weapon_pictures);
    state->weapons_on = 0xDF;

    for (int n = 0; n < state->weapon_count; n++) {
        state->weapon_pictures[n] = RAC3_FRONT_TEXTURE + 0x24 + n;
    }

    const int map = openrac_front_screen() == OPENRAC_FRONT_CREATE ? g_new_map : g_shown_map;
    state->map_picture = RAC3_FRONT_MAP_PHOTO + map;
    state->map_plan = RAC3_FRONT_MAP_PLAN + map;
    snprintf(state->create_map, sizeof state->create_map, "%s", g_create[CREATE_MAP].value);
    snprintf(state->create_mode, sizeof state->create_mode, "%s", g_create[CREATE_MODE].value);
    snprintf(
        state->map_about,
        sizeof state->map_about,
        "Two bases across a bay. Boats and turbosliders reach the nodes in the middle first."
    );

    return 1;
}

/* Steps a made-up option. */
static void step_option(
    openrac_front_option* options, int count, const openrac_front_command* command
) {
    static const char* const MAPS[] =
        {"Bakisi Isles", "Hoven Gorge", "Outpost X12", "Korgon Outpost", "Metropolis"};
    static const char* const MODES[] = {"Siege", "Capture the Flag", "Deathmatch"};
    static int mode, players = 8;

    for (int n = 0; n < count; n++) {
        openrac_front_option* option = &options[n];

        if (option->id != command->id || option->kind == OPENRAC_FRONT_OPTION_HEADING) {
            continue;
        }
        if (option->kind == OPENRAC_FRONT_OPTION_TOGGLE) {
            option->on = command->value;
        } else if (option->kind == OPENRAC_FRONT_OPTION_SLIDER) {
            option->share = command->share;
            snprintf(
                option->value, sizeof option->value, "%d%%", (int)(command->share * 100.0f + 0.5f)
            );
        } else if (option->kind != OPENRAC_FRONT_OPTION_CHOICE) {
            snprintf(option->value, sizeof option->value, "%.63s", command->text);
        } else if (options == g_create && option->id == CREATE_MAP) {
            g_new_map = (g_new_map + command->value + COUNT(MAPS)) % COUNT(MAPS);
            snprintf(option->value, sizeof option->value, "%s", MAPS[g_new_map]);
        } else if (options == g_create && option->id == CREATE_MODE) {
            mode = (mode + command->value + COUNT(MODES)) % COUNT(MODES);
            snprintf(option->value, sizeof option->value, "%s", MODES[mode]);
        } else if (options == g_create && option->id == CREATE_PLAYERS) {
            players = (players - 2 + command->value + 23) % 23 + 2;
            snprintf(option->value, sizeof option->value, "%d", players);
        }
    }
}

void rac3_front_demo_command(const openrac_front_command* command) {
    switch (command->kind) {
        case OPENRAC_FRONT_DO_SHOW_MAP:
            for (int n = 0; n < COUNT(g_games); n++) {
                g_shown_map =
                    g_games[n].key == command->key ? g_games[n].map - FIRST_MAP : g_shown_map;
            }
            break;
        case OPENRAC_FRONT_DO_REFRESH:
            g_searching = 40;
            break;
        case OPENRAC_FRONT_DO_CREATE_STEP:
        case OPENRAC_FRONT_DO_CREATE_TEXT:
            step_option(g_create, COUNT(g_create), command);
            break;
        case OPENRAC_FRONT_DO_FILTER:
            step_option(g_filters, COUNT(g_filters), command);
            break;
        case OPENRAC_FRONT_DO_SETTING:
        case OPENRAC_FRONT_DO_SETTING_TEXT:
            step_option(g_settings, COUNT(g_settings), command);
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
