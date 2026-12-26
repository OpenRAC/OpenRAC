/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game a player makes in the front end, online or in local play: its options, which of them go
 * together, how they are kept for the next time, and the listing and options block level 39 hosts
 * it with. The rules are the game's own CREATE GAME and
 * ADVANCED OPTIONS pages' (func_L39_0069A630, func_L39_0069AEF0, screens 12 and 13); the PLAYERS
 * page adds the rules the server checks (mp_filters.c). */

#include "mp_bot.h"
#include "mp_custom_map.h"
#include "mp_front.h"
#include "mp_front_live.h"
#include "mp_front_local.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "mp_ui_parts.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

#define COUNT(list) ((int)(sizeof(list) / sizeof((list)[0])))

/* The settings object a listing is packed from (func_L39_006CC120, func_L39_006CC340). */
#define SETTINGS_BYTES 0x1E0u

/* The listing func_L39_006D3A30 hosts. */
#define LISTING_BYTES 0x18Cu
#define LISTING_NAME_LENGTH 0x12
#define LISTING_CITY 0x12u
#define LISTING_REMATCH 0x1Au
#define LISTING_PASSWORD 0x140u
#define LISTING_APPLICATION 0x160u
#define LISTING_MOST 0x164u
#define LISTING_LEAST 0x168u

/* The listing's options, by the numbers func_L39_0069AEF0 packs them with. */
enum {
    PACK_MOST = 1,
    PACK_CHANNEL = 2,
    PACK_WEAPON = 4, /* the first of eight: 1 is not available */
    PACK_RULE_SET = 0xC,
    PACK_CITY = 0xD,
    PACK_TIME = 0xF, /* in fives of minutes */
    PACK_MAP = 0x10, /* from 1 */
    PACK_MODE = 0x11,
    PACK_NO_VEHICLES = 0x13,
    PACK_TEAMS = 0x14,
    PACK_KILLS = 0x15, /* in fives */
    PACK_PLAYER_NAMES = 0x16,
    PACK_CAPTURES = 0x17,
    PACK_STYLE = 0x18,
    PACK_BASES = 0x19,
    PACK_BOOTS = 0x1A,
    PACK_ARMED = 0x1B,
    PACK_AMMO = 0x1C,
};

/* The options the match reads, after the room's pointer at GAME_SETTINGS. Whether names are shown
 * is in the listing alone. */
#define BLOCK_VEHICLES 0x08u /* four of them, one for each kind */
#define BLOCK_NODES 0x0Fu
#define BLOCK_MAP_FLAG 0x10u
#define BLOCK_BASES 0x14u
#define BLOCK_STYLE 0x16u
#define BLOCK_KILLS 0x17u
#define BLOCK_CAPTURES 0x18u
#define BLOCK_WEAPONS 0x19u
#define BLOCK_BOOTS 0x1Au
#define BLOCK_AMMO 0x1Bu
#define BLOCK_ARMED 0x1Cu
#define BLOCK_TEAMS 0x1Du

#define WEAPONS 8
#define WEAPON_TEXTS RAC3_MADDR(0x00248450u) /* the weapons' names (screen 40) */
#define TIME_MOST 35
#define KILLS_MOST 35
#define CAPTURES_MOST 15
/* The first map without vehicles, and the first without nodes, for which Siege is not played. */
#define FIRST_MAP_ON_FOOT 5
#define FIRST_MAP_NO_NODES 6
#define FIRST_CITY 40

enum {
    PAGE_RULES,
    PAGE_WEAPONS,
    PAGE_ADVANCED,
    PAGE_PLAYERS,
    PAGES
};

/* The options' ids. A weapon's and a host rule's number adds to its first. */
enum {
    NEW_NAME = 1,
    NEW_MAP,
    NEW_MODE,
    NEW_TIME,
    NEW_KILLS,
    NEW_CAPTURES,
    NEW_STYLE,
    NEW_TEAMS,
    NEW_MOST,
    NEW_SEATS,
    NEW_PASSWORD,
    NEW_VEHICLES,
    NEW_NODES,
    NEW_BASES,
    NEW_NAMES,
    NEW_ARMED,
    NEW_AMMO,
    NEW_BOOTS,
    NEW_BOTS,
    NEW_BOT_SKILL,
    NEW_WEAPON = 40,
    NEW_HOST_RULE = 60,
    NEW_HEADING = 100,
};

/* The game as the player wants it: what the map or the mode rules out is kept for the next. */
static struct {
    int started;
    char name[LISTING_NAME_LENGTH * 2 + 1];
    char password[17];
    int map, mode, time, kills, captures, style;
    int custom; /* the server's own map over `map`, 0 for none */
    int teams, most, seats;
    int bots, bot_skill;
    int vehicles, nodes, bases, names, armed, ammo, boots;
    int weapons[WEAPONS];
} g_new;

/* ---- What goes together ---- */

static int has_siege(int map) {
    return map < FIRST_MAP_NO_NODES;
}

static int has_vehicles(void) {
    return g_new.map < FIRST_MAP_ON_FOOT;
}

/* Attrition is played over the nodes, so it needs them and the bases' turrets. */
static int is_attrition(void) {
    return g_new.mode == FRONT_SIEGE && g_new.style == 1;
}

static int has_nodes(void) {
    return g_new.map < FIRST_MAP_NO_NODES && g_new.mode != FRONT_DEATHMATCH;
}

static int wants_nodes(void) {
    return has_nodes() && (g_new.nodes || is_attrition());
}

static int wants_bases(void) {
    return has_nodes() && (g_new.bases || is_attrition());
}

static int wants_teams(void) {
    return g_new.mode != FRONT_DEATHMATCH || g_new.teams;
}

/* Returns how many players on this console are told before the room opens. In local play the second
 * joins in the room. */
static int seats(void) {
    return rac3_front_local() ? 1 : g_new.seats;
}

/* Returns the server's own map the game is played on, or NULL for the disc's. Local play and two
 * players on one console have only the disc's (docs/port/MULTIPLAYER_MAPS.md). */
static const mp_custom_map* own_map(void) {
    return seats() == 1 && !rac3_front_local() ? mp_custom_by_number(g_new.custom) : NULL;
}

/* Writes the name of the map the game is played on to `out`. */
static void write_map_name(char* out, size_t size) {
    rac3_front_write_map_name(out, size, g_new.map, own_map() != NULL ? g_new.custom : 0);
}

/* A game has to end: without another limit it has a time limit. */
static int time_limit(void) {
    const int open = (g_new.mode == FRONT_CTF && g_new.captures == 0)
                     || (g_new.mode == FRONT_DEATHMATCH && g_new.kills == 0);

    return open && g_new.time == 0 ? 5 : g_new.time;
}

/* The settings of a new game that are kept for the next, in local play and online alike: the option
 * each is saved as, its first value, the largest it can have and the step between two of them. The
 * name, the password and the number of players here are for one game alone. */
static const struct {
    const char* key;
    int* value;
    int first, most, step;
} KEPT[] = {
    {"game_new_map", &g_new.map, 0, FRONT_MAPS - 1, 1},
    {"game_new_mode", &g_new.mode, FRONT_DEATHMATCH, FRONT_MODES - 1, 1},
    {"game_new_time", &g_new.time, 20, TIME_MOST, 5},
    {"game_new_kills", &g_new.kills, 20, KILLS_MOST, 5},
    {"game_new_captures", &g_new.captures, 3, CAPTURES_MOST, 1},
    {"game_new_style", &g_new.style, 0, 1, 1},
    {"game_new_teams", &g_new.teams, 0, 1, 1},
    {"game_new_most", &g_new.most, 8, RAC3_ROOM_MAX, 1},
    {"game_new_vehicles", &g_new.vehicles, 1, 1, 1},
    {"game_new_nodes", &g_new.nodes, 1, 1, 1},
    {"game_new_bases", &g_new.bases, 1, 1, 1},
    {"game_new_names", &g_new.names, 1, 1, 1},
    {"game_new_armed", &g_new.armed, 0, 1, 1},
    {"game_new_ammo", &g_new.ammo, 0, 1, 1},
    {"game_new_boots", &g_new.boots, 0, 1, 1},
    {"game_new_bots", &g_new.bots, 0, MP_BOTS_MOST, 1},
    {"game_new_bot_skill", &g_new.bot_skill, MP_BOT_NORMAL, MP_BOT_SKILLS - 1, 1},
};

/* The weapons are kept as one number, a bit for each. */
#define KEPT_WEAPONS "game_new_weapons"
#define ALL_WEAPONS ((1 << WEAPONS) - 1)

/* Returns the weapons the game has, a bit for each. */
static int weapon_bits(void) {
    int bits = 0;
    for (int n = 0; n < WEAPONS; n++) {
        bits |= g_new.weapons[n] ? 1 << n : 0;
    }

    return bits;
}

/* Reads the settings of the last game made. A value the menus could not have set is left out. */
static void read_kept(void) {
    for (int n = 0; n < COUNT(KEPT); n++) {
        const int value = openrac_game_option(KEPT[n].key, KEPT[n].first);
        const int valid = value >= 0 && value <= KEPT[n].most && value % KEPT[n].step == 0;

        *KEPT[n].value = valid ? value : KEPT[n].first;
    }

    const int weapons = openrac_game_option(KEPT_WEAPONS, ALL_WEAPONS);

    for (int n = 0; n < WEAPONS; n++) {
        g_new.weapons[n] = weapons >> n & 1;
    }

    /* A file changed by hand may ask for Siege where there is none, or for one player. */
    g_new.mode = g_new.mode == FRONT_SIEGE && !has_siege(g_new.map) ? FRONT_CTF : g_new.mode;
    g_new.most = g_new.most < 2 ? 2 : g_new.most;
}

/* Keeps the settings of the game just made. */
static void keep(void) {
    for (int n = 0; n < COUNT(KEPT); n++) {
        openrac_game_set_option(KEPT[n].key, *KEPT[n].value);
    }

    openrac_game_set_option(KEPT_WEAPONS, weapon_bits());
}

/* Starts with the settings of the last game made here, or with the first ones. */
static void start(void) {
    if (!g_new.started) {
        memset(&g_new, 0, sizeof g_new);
        g_new.started = 1;
        g_new.seats = 1;
        read_kept();
    }

    /* Local play may come before the login, which knows the player's name. */
    if (g_new.name[0] != 0 || net_login.name[0] == 0) {
        return;
    }

    /* The name leaves the player key's tag out. */
    char owner[33];

    rac3_front_copy(owner, sizeof owner, net_login.name);
    owner[strcspn(owner, "#")] = 0;

    for (size_t length = strlen(owner); length > 0 && owner[length - 1] == ' '; length--) {
        owner[length - 1] = 0;
    }

    char name[64];

    openrac_say_with(name, sizeof name, "{0}'s game", (const char* const[]){owner, NULL});
    rac3_front_copy(
        g_new.name, sizeof g_new.name, strlen(name) <= LISTING_NAME_LENGTH ? name : owner
    );
}

/* Returns what the row of the players on this screen says under it. */
static const char* seats_help(void) {
    /* The keyboard counts too, while nobody else has it. */
    return openrac_say(
        g_new.seats == 2 && openrac_game_player_input(1, NULL, 0) == 0
            ? "Connect a second controller."
            : "Two players share the screen, each with a controller."
    );
}

/* Returns the most players a game here can have. */
static int most_players(void) {
    const int most = mp_net_max_players();

    return most >= 2 ? most : 8;
}

/* Returns the most bots that fit into the game beside this console's players, 0 for none here. */
static int most_bots(void) {
    /* The server has to know them, and the system has to start other copies of the game. */
    if (rac3_front_local() || mp_bots_offered() == 0 || !mp_bots_possible()) {
        return 0;
    }

    const int fit = g_new.most - g_new.seats;

    return fit < mp_bots_offered() ? fit : mp_bots_offered();
}

/* Returns how many bots come: those wanted, as far as they fit. */
static int bots_coming(void) {
    return g_new.bots < most_bots() ? g_new.bots : most_bots();
}

/* ---- The list of options ---- */

static openrac_front_option g_options[64];
static int g_option_count;

static openrac_front_option* add(int id, int kind, int page, const char* label, const char* help) {
    openrac_front_option* option =
        &g_options[g_option_count < COUNT(g_options) ? g_option_count++ : COUNT(g_options) - 1];

    memset(option, 0, sizeof *option);
    option->id = id;
    option->kind = kind;
    option->page = page;
    option->enabled = 1;
    snprintf(option->label, sizeof option->label, "%s", label);
    snprintf(option->help, sizeof option->help, "%s", help);

    openrac_to_capitals(option->label);

    return option;
}

/* Adds an option the game names itself. */
static openrac_front_option* add_named(int id, int kind, int page, int text, const char* help) {
    char label[40];

    rac3_front_text(label, sizeof label, text);

    return add(id, kind, page, label, help);
}

static void add_heading(int page, const char* label) {
    add(NEW_HEADING + g_option_count, OPENRAC_FRONT_OPTION_HEADING, page, label, "");
}

static void set_switch(openrac_front_option* option, int on, int enabled) {
    option->on = on;
    option->enabled = enabled;
}

static void set_limit(openrac_front_option* option, int limit, int none_text) {
    if (limit == 0) {
        rac3_front_text(option->value, sizeof option->value, none_text);
    } else {
        snprintf(option->value, sizeof option->value, "%d", limit);
    }
}

/* The players that the computer plays. */
static void list_bots(void) {
    static const char* const SKILLS[MP_BOT_SKILLS] = {"bots|Easy", "bots|Normal", "bots|Hard"};
    static const char* const SKILL_HELP[MP_BOT_SKILLS] = {
        "They aim badly and see you late.",
        "They play as most people do.",
        "They dodge, hide and use every trick.",
    };

    if (most_bots() == 0) {
        return;
    }

    openrac_front_option* option =
        add(NEW_BOTS,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Bots"),
            openrac_say("Players the computer plays. They leave when a player needs the place."));

    snprintf(option->value, sizeof option->value, "%d", bots_coming());

    /* Without bots there is no skill to choose. */
    if (bots_coming() == 0) {
        return;
    }

    option =
        add(NEW_BOT_SKILL,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Bot skill"),
            openrac_say(SKILL_HELP[g_new.bot_skill]));
    rac3_front_copy(option->value, sizeof option->value, openrac_say(SKILLS[g_new.bot_skill]));
}

static void list_rules(void) {
    openrac_front_option* option;

    add_heading(PAGE_RULES, openrac_say("Game"));

    /* Nobody looks for a local game in a list. */
    if (!rac3_front_local()) {
        option =
            add(NEW_NAME,
                OPENRAC_FRONT_OPTION_TEXT,
                PAGE_RULES,
                openrac_say("Name"),
                openrac_say("What the game is called in the list."));
        option->most = LISTING_NAME_LENGTH;
        rac3_front_copy(option->value, sizeof option->value, g_new.name);
    }

    option =
        add(NEW_MAP,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Map"),
            mp_custom_count() > 0 && seats() == 1 && !rac3_front_local()
                ? openrac_say("Where the game is played. The last maps are this server's own.")
                : openrac_say("Where the game is played."));
    write_map_name(option->value, sizeof option->value);

    static const char* const MODE_HELP[FRONT_MODES] = {
        "Destroy the other team's base. Nodes bring your team closer to it.",
        "Take the other team's flag to your own base.",
        "Beat as many others as you can.",
    };
    option =
        add(NEW_MODE,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Mode"),
            openrac_say(MODE_HELP[g_new.mode]));
    rac3_front_copy(option->value, sizeof option->value, rac3_front_mode_name(g_new.mode, 0));

    option =
        add(NEW_TIME,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Time limit"),
            openrac_say("The game ends after this long."));

    if (time_limit() == 0) {
        rac3_front_text(option->value, sizeof option->value, 0x1328);
    } else {
        openrac_say_count(
            option->value, sizeof option->value, time_limit(), "{0} minute", "{0} minutes", NULL
        );
    }

    if (g_new.mode == FRONT_SIEGE) {
        option = add_named(
            NEW_STYLE,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            0x18B5,
            openrac_say("Attrition: nodes your team holds wear the other base down.")
        );
        rac3_front_text(option->value, sizeof option->value, g_new.style ? 0x18B6 : 0x1658);
    } else if (g_new.mode == FRONT_CTF) {
        option = add_named(
            NEW_STYLE,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            0x1629,
            openrac_say("Chaos: a flag counts even while your own is taken.")
        );
        rac3_front_text(option->value, sizeof option->value, g_new.style ? 0x1659 : 0x1658);
        option = add_named(
            NEW_CAPTURES,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            0x1656,
            openrac_say("The first team with this many flags wins.")
        );
        set_limit(option, g_new.captures, 0x1657);
    } else {
        option = add_named(
            NEW_KILLS,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            0xF52,
            openrac_say("The first with this many kills wins.")
        );
        set_limit(option, g_new.kills, 0x1328);
        option = add_named(
            NEW_TEAMS,
            OPENRAC_FRONT_OPTION_TOGGLE,
            PAGE_RULES,
            0x162B,
            openrac_say("Play in up to eight teams, or everyone alone.")
        );
        set_switch(option, g_new.teams, 1);
    }
}

/* Who may come into a game online, and how many. In local play whoever has a controller joins. */
static void list_room(void) {
    openrac_front_option* option;

    add_heading(PAGE_RULES, openrac_say("Players"));
    option =
        add(NEW_MOST,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Most players"),
            openrac_say("How many players fit in."));
    snprintf(option->value, sizeof option->value, "%d", g_new.most);
    option =
        add(NEW_SEATS,
            OPENRAC_FRONT_OPTION_CHOICE,
            PAGE_RULES,
            openrac_say("Players on this screen"),
            seats_help());
    snprintf(option->value, sizeof option->value, "%d", g_new.seats);
    list_bots();
    option =
        add(NEW_PASSWORD,
            OPENRAC_FRONT_OPTION_SECRET,
            PAGE_RULES,
            openrac_say("Password"),
            openrac_say("Only players who know it can join. Leave it empty for none."));
    option->most = 16;
    rac3_front_copy(option->value, sizeof option->value, g_new.password);
}

static void list_weapons(void) {
    openrac_front_option* option;

    add_heading(PAGE_WEAPONS, openrac_say("Weapons in the game"));

    for (int n = 0; n < WEAPONS; n++) {
        option = add_named(
            NEW_WEAPON + n,
            OPENRAC_FRONT_OPTION_TOGGLE,
            PAGE_WEAPONS,
            GREF(int32_t, WEAPON_TEXTS + 4u * (gaddr)n),
            ""
        );
        set_switch(option, g_new.weapons[n], 1);
    }

    add_heading(PAGE_WEAPONS, openrac_say("How they are given"));
    option = add_named(
        NEW_ARMED,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_WEAPONS,
        0x17F2,
        openrac_say("Everyone starts with the weapons instead of finding them.")
    );
    set_switch(option, g_new.armed, 1);
    option = add_named(
        NEW_AMMO,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_WEAPONS,
        0x17F1,
        openrac_say("Weapons never run out.")
    );
    set_switch(option, g_new.ammo, 1);
}

static void list_advanced(void) {
    openrac_front_option* option;

    add_heading(PAGE_ADVANCED, openrac_say("On the map"));
    option = add_named(
        NEW_VEHICLES,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_ADVANCED,
        0xF41,
        has_vehicles() ? openrac_say("Turbosliders and hovercrafts.")
                       : openrac_say("This map has none.")
    );
    set_switch(option, has_vehicles() && g_new.vehicles, has_vehicles());
    option = add_named(
        NEW_NODES,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_ADVANCED,
        0x1628,
        !has_nodes()     ? openrac_say("This map or mode has none.")
        : is_attrition() ? openrac_say("Attrition is played over the nodes.")
                         : openrac_say("Take them to come back closer to the fight.")
    );
    set_switch(option, wants_nodes(), has_nodes() && !is_attrition());
    option = add_named(
        NEW_BASES,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_ADVANCED,
        0x17F0,
        openrac_say("Turrets guard the bases.")
    );
    set_switch(option, wants_bases(), has_nodes() && !is_attrition());

    add_heading(PAGE_ADVANCED, openrac_say("The players"));
    option = add_named(
        NEW_NAMES,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_ADVANCED,
        0x1642,
        openrac_say("Names over the other players' heads.")
    );
    set_switch(option, g_new.names, 1);
    option = add_named(
        NEW_BOOTS,
        OPENRAC_FRONT_OPTION_TOGGLE,
        PAGE_ADVANCED,
        0x17F3,
        openrac_say("Everyone has the Charge Boots.")
    );
    set_switch(option, g_new.boots, 1);
}

/* The rules the server checks: who may come in, on what and how close. */
static void list_host_rules(void) {
    add_heading(PAGE_PLAYERS, openrac_say("Who may join"));

    for (int row = 0; row < mp_filter_count(1); row++) {
        const char* value = mp_filter_value(1, row, mp_filter_choice(1, row));

        const int toggles =
            mp_filter_value(1, row, 1) != NULL && mp_filter_value(1, row, 2) == NULL;

        if (mp_filter_name(1, row) == NULL) {
            continue;
        }

        openrac_front_option* option =
            add(NEW_HOST_RULE + row,
                toggles ? OPENRAC_FRONT_OPTION_TOGGLE : OPENRAC_FRONT_OPTION_CHOICE,
                PAGE_PLAYERS,
                openrac_say(mp_filter_name(1, row)),
                "");

        option->on = toggles && mp_filter_choice(1, row) == 1;
        rac3_front_copy(
            option->value, sizeof option->value, value != NULL ? openrac_say(value) : ""
        );
    }
}

/* What the map is good for, in one sentence. */
static void describe_map(char* out, size_t size) {
    const mp_custom_map* own = own_map();
    char maker[128] = "";

    if (own != NULL && own->maker[0] != 0) {
        const char* const values[] = {own->maker, NULL};

        openrac_say_with(maker, sizeof maker, "Made by {0}.", values);
    }

    snprintf(
        out,
        size,
        "%s%s%s %s",
        maker,
        maker[0] != 0 ? " " : "",
        has_siege(g_new.map) ? openrac_say("Siege, Capture the Flag and Deathmatch.")
                             : openrac_say("Capture the Flag and Deathmatch."),
        has_vehicles()         ? openrac_say("Vehicles and nodes.")
        : has_siege(g_new.map) ? openrac_say("Nodes, no vehicles.")
                               : openrac_say("On foot.")
    );
}

void rac3_front_fill_create(openrac_front_state* state) {
    static const char* const NAMES[PAGES] = {"RULES", "WEAPONS", "ADVANCED", "PLAYERS"};
    static const char* names[PAGES];

    const int local = rac3_front_local();

    start();
    g_option_count = 0;
    list_rules();

    if (!local) {
        list_room();
        list_host_rules();
    }

    list_weapons();
    list_advanced();
    state->create = g_options;
    state->create_count = g_option_count;

    /* The language can change between two frames. */
    for (int page = 0; page < PAGES; page++) {
        names[page] = openrac_say(NAMES[page]);
    }

    state->create_pages = names;
    /* The page about who may join is the last. */
    state->create_page_count = local ? PAGE_PLAYERS : PAGES;

    if (openrac_front_screen() == OPENRAC_FRONT_CREATE) {
        state->map_picture = RAC3_FRONT_MAP_PHOTO + g_new.map;
        state->map_plan = RAC3_FRONT_MAP_PLAN + g_new.map;
        describe_map(state->map_about, sizeof state->map_about);
        write_map_name(state->create_map, sizeof state->create_map);
        rac3_front_copy(
            state->create_mode, sizeof state->create_mode, rac3_front_mode_name(g_new.mode, 0)
        );
    }
}

/* ---- Its changes ---- */

/* Returns `value` moved by `by`, round a list of `count`. */
static int step_round(int value, int by, int count) {
    return ((value + by) % count + count) % count;
}

/* Returns `value` moved by `by` steps of `size`, from 0 to `most` and round. */
static int step_limit(int value, int by, int size, int most) {
    return step_round(value / size, by, most / size + 1) * size;
}

/* Moves to another map: the disc's, then the server's own. */
static void step_map(int by) {
    const mp_custom_map* own = own_map();
    const int count = FRONT_MAPS + (seats() == 1 && !rac3_front_local() ? mp_custom_count() : 0);
    int at = g_new.map;

    for (int n = 0; own != NULL && n < mp_custom_count(); n++) {
        at = mp_custom_at(n) == own ? FRONT_MAPS + n : at;
    }

    at = step_round(at, by, count);
    own = at >= FRONT_MAPS ? mp_custom_at(at - FRONT_MAPS) : NULL;
    g_new.map = own != NULL ? own->base - FRONT_FIRST_LEVEL : at;
    g_new.custom = own != NULL ? own->number : 0;
}

void rac3_front_create_step(int id, int by) {
    start();

    if (id >= NEW_WEAPON && id < NEW_WEAPON + WEAPONS) {
        g_new.weapons[id - NEW_WEAPON] = by != 0;
        return;
    }

    if (id >= NEW_HOST_RULE && id < NEW_HOST_RULE + mp_filter_count(1)) {
        const int row = id - NEW_HOST_RULE;
        const int toggles = mp_filter_value(1, row, 2) == NULL;

        /* A toggle says what it wants to be; a choice says which way. */
        if (!toggles || mp_filter_choice(1, row) != by) {
            mp_filter_step(1, row, toggles ? 1 : by);
        }

        return;
    }

    switch (id) {
        case NEW_MAP:
            /* A map two players here cannot play together is passed over. */
            do {
                step_map(by < 0 ? -1 : 1);
            } while (mp_net_map_seats(g_new.map) < seats());

            /* A map without bases to besiege is played for the flag. */
            if (g_new.mode == FRONT_SIEGE && !has_siege(g_new.map)) {
                g_new.mode = FRONT_CTF;
            }

            break;
        case NEW_MODE:
            g_new.mode = step_round(g_new.mode, by, FRONT_MODES);

            if (g_new.mode == FRONT_SIEGE && !has_siege(g_new.map)) {
                g_new.mode = step_round(g_new.mode, by, FRONT_MODES);
            }

            break;
        case NEW_TIME:
            g_new.time = step_limit(time_limit(), by, 5, TIME_MOST);

            /* None is passed over in a game that would never end. */
            if (g_new.time == 0 && time_limit() != 0) {
                g_new.time = by < 0 ? TIME_MOST : 5;
            }

            break;
        case NEW_KILLS:
            g_new.kills = step_limit(g_new.kills, by, 5, KILLS_MOST);
            break;
        case NEW_CAPTURES:
            g_new.captures = step_limit(g_new.captures, by, 1, CAPTURES_MOST);
            break;
        case NEW_STYLE:
            g_new.style = !g_new.style;
            break;
        case NEW_TEAMS:
            g_new.teams = by;
            break;
        case NEW_MOST:
            g_new.most = step_round(g_new.most - 2, by, most_players() - 1) + 2;
            break;
        case NEW_SEATS:
            rac3_front_seats_step();
            break;
        case NEW_BOTS:
            g_new.bots = step_round(bots_coming(), by, most_bots() + 1);
            break;
        case NEW_BOT_SKILL:
            g_new.bot_skill = step_round(g_new.bot_skill, by, MP_BOT_SKILLS);
            break;
        case NEW_VEHICLES:
            g_new.vehicles = by;
            break;
        case NEW_NODES:
            g_new.nodes = by;
            break;
        case NEW_BASES:
            g_new.bases = by;
            break;
        case NEW_NAMES:
            g_new.names = by;
            break;
        case NEW_ARMED:
            g_new.armed = by;
            break;
        case NEW_AMMO:
            g_new.ammo = by;
            break;
        case NEW_BOOTS:
            g_new.boots = by;
            break;
        default:
            break;
    }
}

void rac3_front_create_text(int id, const char* text) {
    start();

    if (id == NEW_NAME && text[0] != 0) {
        rac3_front_copy(g_new.name, sizeof g_new.name, text);
    } else if (id == NEW_PASSWORD) {
        rac3_front_copy(g_new.password, sizeof g_new.password, text);
    }
}

int rac3_front_seats(void) {
    start();

    return seats();
}

void rac3_front_seats_step(void) {
    start();

    /* The server has been told how many come. */
    if (room.in || rac3_front_waits()) {
        return;
    }
    /* The second player would not fit on the map chosen so far. */
    if (g_new.seats == 1 && mp_net_map_seats(g_new.map) < 2) {
        /* The player sees the map here, and chooses another. */
        if (openrac_front_screen() == OPENRAC_FRONT_CREATE) {
            rac3_front_tell("CREATE GAME", "Two players cannot share the screen on this map.");
            return;
        }

        /* In the list of games the map of a new one is not shown: the next that fits is taken. */
        g_new.seats = 2;
        rac3_front_create_step(NEW_MAP, 1);
        return;
    }

    g_new.seats = g_new.seats == 2 ? 1 : 2;
}

/* ---- Hosting it ---- */

/* Fills the options the host's match reads, as func_L39_0069AEF0 does. */
static void write_block(void) {
    const struct {
        uint32_t offset;
        int value;
    } VALUES[] = {
        {BLOCK_VEHICLES, has_vehicles() && g_new.vehicles},
        {BLOCK_VEHICLES + 1, has_vehicles() && g_new.vehicles},
        {BLOCK_VEHICLES + 2, has_vehicles() && g_new.vehicles},
        {BLOCK_VEHICLES + 3, has_vehicles() && g_new.vehicles},
        {BLOCK_NODES, wants_nodes()},
        {BLOCK_BASES, wants_bases()},
        {BLOCK_STYLE, g_new.mode != FRONT_DEATHMATCH && g_new.style},
        {BLOCK_KILLS, g_new.kills},
        {BLOCK_CAPTURES, g_new.captures},
        {BLOCK_WEAPONS, weapon_bits()},
        {BLOCK_BOOTS, g_new.boots},
        {BLOCK_AMMO, g_new.ammo},
        {BLOCK_ARMED, g_new.armed},
        {BLOCK_TEAMS, wants_teams()},
    };

    for (int n = 0; n < COUNT(VALUES); n++) {
        GREF(uint8_t, GAME_SETTINGS + VALUES[n].offset) = (uint8_t)VALUES[n].value;
    }

    if (g_new.map >= FIRST_MAP_NO_NODES) {
        GREF(uint8_t, GAME_SETTINGS + BLOCK_MAP_FLAG) = 0;
    }
}

/* Packs the options into the numbers the list shows the game with. */
static void pack_options(gaddr settings, gaddr listing, int city) {
    const struct {
        int option, value;
    } VALUES[] = {
        {PACK_MOST, g_new.most},
        {PACK_MAP, g_new.map + 1},
        {PACK_TIME, time_limit() / 5},
        {PACK_MODE, g_new.mode},
        {PACK_TEAMS, wants_teams()},
        {PACK_KILLS, g_new.kills / 5},
        {PACK_PLAYER_NAMES, g_new.names},
        {PACK_STYLE, g_new.mode != FRONT_DEATHMATCH && g_new.style},
        {PACK_CAPTURES, g_new.captures},
        {PACK_BASES, wants_bases()},
        {PACK_BOOTS, g_new.boots},
        {PACK_ARMED, g_new.armed},
        {PACK_AMMO, g_new.ammo},
        {PACK_NO_VEHICLES, !(has_vehicles() && g_new.vehicles)},
        {PACK_CITY, city},
        {PACK_RULE_SET, 0},
        {PACK_CHANNEL, M_WORLD_LOBBY}, /* the server's one channel, joined or not */
    };

    mp_func_L39_006CC120(settings);

    for (int n = 0; n < COUNT(VALUES); n++) {
        mp_func_L39_006CC340(settings, VALUES[n].option, VALUES[n].value);
    }

    for (int n = 0; n < WEAPONS; n++) {
        mp_func_L39_006CC340(settings, PACK_WEAPON + n, !g_new.weapons[n]);
    }

    mp_func_L39_006CC360(settings, listing);
    mp_func_L39_006CC158(settings, 2);
}

/* Writes the listing's words: its padded name, then the city and rematch numbers in it. */
static void write_listing(gaddr listing, int city) {
    char* text = (char*)G(listing);
    char name[LISTING_NAME_LENGTH + 1];

    mp_text_game(name, sizeof name, g_new.name);
    snprintf(text, LISTING_PASSWORD, "%-18.18s%08X%04X", name, (unsigned)city, 0u);
    snprintf((char*)G(listing + LISTING_PASSWORD), sizeof g_new.password, "%s", g_new.password);
    GREF(int32_t, listing + LISTING_APPLICATION) = mp_func_00183BDC();
    GREF(int32_t, listing + LISTING_MOST) = g_new.most;
    GREF(int32_t, listing + LISTING_LEAST) = 1;
}

/* The lobby context's account, and the login's name in it. */
#define CONTEXT_ACCOUNT 0x30u
#define ACCOUNT_NAME 4u
#define SETTINGS_TEAMS 0xD0u /* tNW_GameSettings: each slot's team */

/* Adds the second player on this console to the room just made. */
static void add_second(gaddr game) {
    static gaddr name;
    const gaddr teams = GREF(gaddr, GAME_SETTINGS) + SETTINGS_TEAMS;

    if (name == 0) {
        name = openrac_guest_static(32);
    }

    const char* owner =
        (const char*)G(GREF(gaddr, GREF(gaddr, LOBBY_CONTEXT) + CONTEXT_ACCOUNT) + ACCOUNT_NAME);

    snprintf((char*)G(name), 32, strlen(owner) < 10 ? "%s ~ %d" : "%.12s~%d", owner, 2);
    mp_func_L39_006D4ED8(game, 1, name, 0, GREF(int16_t, teams + 2u), 0, 0);
}

/* The screen object of the disc's Local Create Game (seen in game code: func_L39_006AC468,
 * func_L39_006AC860). The map is what its first widget has selected and the time limit its third
 * widget's number. */
#define LOCAL_CHOICE_SELECTED 0x1468u
#define LOCAL_SPINNER_VALUE 0x64u
#define LOCAL_MODE 0x2A8u
#define LOCAL_NO_VEHICLES 0x2B0u
#define LOCAL_TEAMS 0x2B4u
#define LOCAL_NAMES 0x2B8u
#define LOCAL_STYLE 0x2BCu
#define LOCAL_BASES 0x2C0u
#define LOCAL_AMMO 0x2C4u
#define LOCAL_ARMED 0x2C8u
#define LOCAL_BOOTS 0x2CCu
#define LOCAL_WEAPONS 0x2D0u /* a byte for each of the eight */
#define LOCAL_TIME 0x2D8u
#define LOCAL_KILLS 0x2DCu
#define LOCAL_CAPTURES 0x2E0u
#define LOCAL_NODES 0x2E4u /* a byte */

void rac3_front_create_local(gaddr screen) {
    start();

    const struct {
        uint32_t offset;
        int value;
    } VALUES[] = {
        {LOCAL_MODE, g_new.mode},
        {LOCAL_NO_VEHICLES, !(has_vehicles() && g_new.vehicles)},
        {LOCAL_TEAMS, wants_teams()},
        {LOCAL_NAMES, g_new.names},
        {LOCAL_STYLE, g_new.mode != FRONT_DEATHMATCH && g_new.style},
        {LOCAL_BASES, wants_bases()},
        {LOCAL_AMMO, g_new.ammo},
        {LOCAL_ARMED, g_new.armed},
        {LOCAL_BOOTS, g_new.boots},
        {LOCAL_TIME, time_limit()},
        {LOCAL_KILLS, g_new.kills},
        {LOCAL_CAPTURES, g_new.captures},
    };

    for (int n = 0; n < COUNT(VALUES); n++) {
        GREF(int32_t, screen + VALUES[n].offset) = VALUES[n].value;
    }

    for (int n = 0; n < WEAPONS; n++) {
        GREF(uint8_t, screen + LOCAL_WEAPONS + (gaddr)n) = (uint8_t)g_new.weapons[n];
    }

    GREF(uint8_t, screen + LOCAL_NODES) = (uint8_t)wants_nodes();
    GREF(int32_t, mp_ui_widget(screen, 0) + LOCAL_CHOICE_SELECTED) = g_new.map;
    GREF(int32_t, mp_ui_widget(screen, 2) + LOCAL_SPINNER_VALUE) = time_limit();
    keep();
}

void rac3_front_describe_new(openrac_front_match* match) {
    start();

    const front_rules rules = {
        .weapons = (unsigned)weapon_bits(),
        .vehicles = has_vehicles() && g_new.vehicles,
        .deathmatch = g_new.mode == FRONT_DEATHMATCH,
        .ammo = g_new.ammo,
        .armed = g_new.armed,
        .boots = g_new.boots,
    };

    match->minutes = time_limit();
    rac3_front_describe_rules(match->rules, sizeof match->rules, &rules);
}

int rac3_front_create(void) {
    static gaddr listing, settings;
    const gaddr context = GREF(gaddr, LOBBY_CONTEXT);

    start();

    if (context == 0) {
        return 0;
    }

    if (listing == 0) {
        listing = openrac_guest_static(LISTING_BYTES);
        settings = openrac_guest_static(SETTINGS_BYTES);
    }

    const gaddr game = GREF(gaddr, context + CONTEXT_GAME);
    const int city = lobby.city >= FIRST_CITY ? lobby.city : FIRST_CITY;

    memset(G(listing), 0, LISTING_BYTES);
    g_new.most = g_new.most > most_players() ? most_players() : g_new.most;
    g_new.most = g_new.most < g_new.seats ? g_new.seats : g_new.most;
    GREF(int32_t, NET_BLOCK + 0x17Cu) = 0;
    write_block();
    write_listing(listing, city);
    pack_options(settings, listing, city);

    const mp_custom_map* own = own_map();

    mp_custom_choose(own != NULL ? own->number : 0);

    mp_bots_want(bots_coming(), (enum mp_bot_skill)g_new.bot_skill);

    /* The server is told how many seats this console fills. */
    mp_net_create_seats(g_new.seats);
    const int made = mp_func_L39_006D3A30(game, listing, g_new.seats, 0);

    mp_net_create_seats(0);
    memset(G(listing + LISTING_PASSWORD), 0, sizeof g_new.password);

    if (!made) {
        return 0;
    }

    keep();

    if (g_new.seats == 2) {
        add_second(game);
    }

    GREF(int32_t, GREF(gaddr, LOCAL_PLAYERS)) = g_new.seats;
    GREF(uint8_t, NET_BLOCK + 0xAAu) = g_new.seats == 2;
    mp_func_00196208();

    return 1;
}
