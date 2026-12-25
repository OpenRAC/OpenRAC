/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Screen 35's statistics without opening its Medius widgets. The retail and verified
 * ladders use the same packets but put different numbers in the same columns. */
#include "mp_front_parts.h"
#include "mp_net_internal.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define CACHE_MS 30000  /* Reopening a player card should not start another set of reads. */
#define RANK_LIMIT 4096 /* Bound the space a server can make each list occupy. */
#define FACT_LIMIT 144  /* A hundred columns, section titles and eight career values. */
#define CAREER_VALUES 8
#define CAREER_START_DEVIATION 350.0f /* a new career's, beside its rating of 1350 */
#define INDEX_VALUES 9
#define EXTRA_BOARD (RAC3_RANK_CLANS + 1)

/* See L39_006DF760.c:68-227 and screen 35's stat definitions in L39_006C69C0.c:43. */
enum record_page {
    OVERVIEW,
    SIEGE,
    CTF,
    DEATHMATCH,
    WEAPONS,
    EXTRAS
};

static const char* const pages[] = {"OVERVIEW", "SIEGE", "CTF", "DEATHMATCH", "WEAPONS", "EXTRAS"};

/* The four sections share a layout. Zero means that mode does not count the objective. */
typedef struct {
    int rating, games, wins, losses, win_ratio, kills, deaths, kill_ratio, suicides;
    int nodes, damage, avg_kills, avg_deaths, avg_suicides, avg_nodes, avg_damage;
    int career; /* net_rating_index in mp_core/net/reservation.c:93 swaps CTF and DM. */
} mode_columns;

static const mode_columns modes[] =
    {[OVERVIEW] = {1, 11, 2, 3, 4, 5, 6, 8, 7, 10, 9, 69, 70, 71, 72, 73, 3},
     [SIEGE] = {17, 46, 38, 39, 40, 41, 42, 43, 66, 45, 44, 74, 75, 78, 76, 77, 0},
     [CTF] = {19, 64, 54, 55, 56, 57, 58, 59, 67, 61, 60, 79, 80, 85, 81, 82, 2},
     [DEATHMATCH] = {18, 53, 47, 48, 49, 50, 51, 52, 68, 0, 0, 86, 87, 88, 0, 0, 1}};

/* PACKET_RESULTS INDEX schema 1, MP_PROTOCOL.md, "Medius reads". */
enum verified_column {
    INDEX_POINTS,
    INDEX_FINISHED,
    INDEX_WINS,
    INDEX_KILLS,
    INDEX_DEATHS,
    INDEX_SUICIDES,
    INDEX_NET_KILLS,
    INDEX_PARTIALS,
    INDEX_SECONDS
};

/* The rankings a player can choose between, in the order they step through them. */
static const openrac_front_board retail_boards[] = {
    {RAC3_RANK_OVERALL, "OVERALL", 0},
    {RAC3_RANK_SIEGE, "SIEGE", 0},
    {RAC3_RANK_CTF, "CTF", 0},
    {RAC3_RANK_DEATHMATCH, "DEATHMATCH", 0},
    {RAC3_RANK_PLAYER_STAT + 5, "KILLS", 0},
    {RAC3_RANK_PLAYER_STAT + 2, "WINS", 0},
    {RAC3_RANK_CLANS, "CLANS", 1},
};
static const openrac_front_board verified_boards[] = {
    {RAC3_RANK_OVERALL, "POINTS", 0},
    {RAC3_RANK_PLAYER_STAT + INDEX_WINS, "WINS", 0},
    {RAC3_RANK_PLAYER_STAT + INDEX_KILLS, "KILLS", 0},
    {RAC3_RANK_PLAYER_STAT + INDEX_FINISHED, "GAMES PLAYED", 0},
};

/* A list grows by complete replies only. Ties share a place but consume separate rows. */
typedef struct {
    int id, column, clan;
    int count, total;
    int loaded, next;
    int64_t fetched;
} rank_list;

/* Keep separate storage so invalidation on logout need only reset the lengths. */
static openrac_front_rank rankings[EXTRA_BOARD + 1][RANK_LIMIT];

/* The game thread publishes these arrays by reference until the next frame. */
static struct {
    unsigned generation;
    int32_t account;
    enum stats_source source;
    int active, requested_slot;
    int viewing, results;
    rank_list lists[EXTRA_BOARD + 1];
    int read, position, rank;
    int reading, locating; /* coalesce refreshes until the corresponding reply */
    int64_t requested;
    int started;
    int32_t row[LADDER_VALUES];
    int known;
    int career_known, dirty;
    float career[CAREER_VALUES];
    int games, wins, losses;
    openrac_front_fact facts[FACT_LIMIT];
    int count, page_count;
    int language; /* of the facts */
} records;

/* Add a section title when value is empty. `label` is English, shown in the game's language. */
static void fact(int page, const char* label, const char* value) {
    /* Leave spare rows untouched when the next account has a shorter record. */
    if (records.count >= FACT_LIMIT) {
        return;
    }

    openrac_front_fact* out = &records.facts[records.count++];
    out->page = page;
    snprintf(out->label, sizeof out->label, "%s", openrac_say(label));
    snprintf(out->value, sizeof out->value, "%s", value);
}

/* Format a counter or a fixed-point value. The game gates small samples and stores zero
 * for ineligible ratios, so use the recorded number (L39_006DC228.c:2581-2622). */
static void number(int page, const char* label, int column, int scale) {
    char text[32];

    if (scale == 1) {
        snprintf(text, sizeof text, "%d", records.row[column]);
    } else {
        snprintf(text, sizeof text, "%.2f", (double)records.row[column] / scale);
    }

    fact(page, label, text);
}

/* Screen 35's scale is 10000 for ratios and averages, 100 for skill points. */
static void counter(int page, const char* label, int column) {
    number(page, label, column, 1);
}

/* Per-game averages use the same scale as ratios. */
static void ratio(int page, const char* label, int column) {
    number(page, label, column, 10000);
}

/* L39_006E0B18.c:39-42,103-109 uploads four float ratings followed by four deviations.
 * These personal estimates are separate from the server's ranking. */
static void career_facts(int page) {
    const int slot = modes[page].career;
    const float rating = records.career[slot];
    const float deviation = records.career[slot + 4];
    char text[32];

    /* Older profiles can have an unset or invalid rating. */
    if (!records.career_known || !isfinite(rating) || rating < 1 || rating > 1000000) {
        return;
    }

    /* The estimate a new player starts with: no game of this mode has changed it yet. */
    if (deviation >= CAREER_START_DEVIATION) {
        return;
    }

    fact(page, "CAREER", "");
    snprintf(text, sizeof text, "%.2f", (double)rating);
    fact(page, "Skill rating", text);

    /* The deviation is the uncertainty of the game's estimate. */
    if (isfinite(deviation) && deviation > 0 && deviation <= 1000000) {
        snprintf(text, sizeof text, "%.2f", (double)deviation);
        fact(page, "Rating uncertainty", text);
    }
}

/* The additional CTF columns are flags captured and saved, then their per-game averages. */
static void mode_facts(int page) {
    const mode_columns* m = &modes[page];
    fact(page, "RECORD", "");
    counter(page, "Games played", m->games);
    counter(page, "Wins", m->wins);
    counter(page, "Losses", m->losses);
    ratio(page, "Win/loss ratio", m->win_ratio);
    number(page, "Ladder score", m->rating, 100);
    counter(page, "Kills", m->kills);
    counter(page, "Deaths", m->deaths);
    ratio(page, "Kill/death ratio", m->kill_ratio);
    counter(page, "Suicides", m->suicides);

    /* Deathmatch has no base or nodes. */
    if (m->nodes) {
        counter(page, "Nodes taken", m->nodes);
        counter(page, "Base damage", m->damage);
    }

    if (page == CTF) {
        counter(page, "Flags captured", 62);
        counter(page, "Flags saved", 63);
    }

    fact(page, "PER GAME", "");
    ratio(page, "Kills", m->avg_kills);
    ratio(page, "Deaths", m->avg_deaths);
    ratio(page, "Suicides", m->avg_suicides);

    if (m->nodes) {
        ratio(page, "Nodes taken", m->avg_nodes);
        ratio(page, "Base damage", m->avg_damage);
    }

    if (page == CTF) {
        ratio(page, "Flags captured", 83);
        ratio(page, "Flags saved", 84);
    }

    /* Clan games also contribute to the player's own record. */
    if (page == OVERVIEW) {
        fact(page, "CLAN GAMES", "");
        counter(page, "Wins", 13);
        counter(page, "Losses", 14);
    }
}

/* Screen 35 pairs text ids 0x17BF..0x17D0 with deaths first and kills second.
 * The match summary reads the low halfword as kills (L39_006E0D90.c:280-282). */
static void weapon_facts(void) {
    static const char* const weapons[] =
        {"N60 STORM",
         "LAVA GUN",
         "GRAVITY BOMB",
         "FLUX RIFLE",
         "MINE GLOVE",
         "MORPH-O-RAY",
         "BLITZ CANNON",
         "ROCKET TUBE",
         "WRENCH"};

    for (int i = 0; i < COUNT(weapons); ++i) {
        fact(WEAPONS, weapons[i], "");
        counter(WEAPONS, "Kills", 21 + 2 * i);
        counter(WEAPONS, "Deaths", 20 + 2 * i);
    }
}

/* The extra tab's text ids 0x18D6..0x18DD describe the counters in L39_006DF760.c:84-91. */
static void extra_facts(void) {
    fact(EXTRAS, "SQUATS", "");
    counter(EXTRAS, "Squats", 89);
    ratio(EXTRAS, "Per game", 90);
    ratio(EXTRAS, "Per kill", 91);
    fact(EXTRAS, "SQUATTED ON", "");
    counter(EXTRAS, "Times squatted on", 92);
    ratio(EXTRAS, "Per game", 93);
    ratio(EXTRAS, "Per death", 94);
    fact(EXTRAS, "TEAM SQUATS", "");
    counter(EXTRAS, "Team squats", 95);
    ratio(EXTRAS, "Per game", 96);
}

/* Completed games include draws. The verified projection does not say how many were losses. */
static void verified_facts(void) {
    const int32_t* v = records.row;
    char text[32];
    records.games = v[INDEX_FINISHED];
    records.wins = v[INDEX_WINS];
    fact(OVERVIEW, "RANKED GAMES", "");
    counter(OVERVIEW, "Games played", INDEX_FINISHED);
    counter(OVERVIEW, "Wins", INDEX_WINS);
    counter(OVERVIEW, "Points", INDEX_POINTS);
    counter(OVERVIEW, "Kills", INDEX_KILLS);
    snprintf(text, sizeof text, "%d", v[INDEX_FINISHED] - v[INDEX_WINS]);
    fact(OVERVIEW, "Losses and draws", text);
    counter(OVERVIEW, "Deaths", INDEX_DEATHS);

    /* With no deaths there is no finite ratio. */
    if (v[INDEX_DEATHS]) {
        snprintf(text, sizeof text, "%.2f", (double)v[INDEX_KILLS] / v[INDEX_DEATHS]);
        fact(OVERVIEW, "Kill/death ratio", text);
    }

    counter(OVERVIEW, "Suicides", INDEX_SUICIDES);
    counter(OVERVIEW, "Kills minus suicides", INDEX_NET_KILLS);
    counter(OVERVIEW, "Unfinished games", INDEX_PARTIALS);
    const int seconds = v[INDEX_SECONDS];
    snprintf(
        text, sizeof text, "%d h %02d min %02d s", seconds / 3600, seconds / 60 % 60, seconds % 60
    );
    fact(OVERVIEW, "Time played", text);
}

/* Rebuild only after a change to the player's data. Keep the tab order stable while loading. */
static void build_facts(void) {
    const int retail = records.source == STATS_RETAIL;
    records.count = 0;
    records.games = records.wins = records.losses = -1;
    records.page_count = retail ? COUNT(pages) : COUNT(modes);

    /* A fresh retail login can have a city number in column zero and no games. */
    if (records.known && retail && records.row[modes[OVERVIEW].games] > 0) {
        records.games = records.row[modes[OVERVIEW].games];
        records.wins = records.row[modes[OVERVIEW].wins];
        records.losses = records.row[modes[OVERVIEW].losses];

        for (int page = OVERVIEW; page <= DEATHMATCH; ++page) {
            mode_facts(page);
            career_facts(page);
        }

        weapon_facts();
        extra_facts();
    } else {
        /* An index can return a zero-filled row for an account with no signed results. */
        if (records.known && !retail
            && (records.row[INDEX_FINISHED] || records.row[INDEX_PARTIALS])) {
            verified_facts();
        }

        for (int page = OVERVIEW; page <= DEATHMATCH; ++page) {
            career_facts(page);
        }
    }

    records.dirty = 0;
}

/* The game's last successful upload can arrive before or after our own read. */
static void personal_row(const int32_t* values) {
    /* A zero-length read means that this account has no row. */
    if (!values) {
        records.dirty |= records.known;
        records.known = 0;
        return;
    }

    if (!records.known || memcmp(records.row, values, sizeof records.row)) {
        memcpy(records.row, values, sizeof records.row);
        records.known = records.dirty = 1;
    }
}

/* Forget all pointers into the old login's data, even on a reconnect to the same endpoint. */
static void sync_records(void) {
    int32_t account;
    const enum stats_source source = mp_net_stats_source(&account);
    if (records.source != source || records.generation != stats.generation
        || records.account != account || !records.page_count) {
        /* Some servers announce their index just after the screen opens. */
        const int reopen = records.generation == stats.generation && records.viewing;
        memset(&records, 0, sizeof records);
        records.viewing = reopen;
        rank_list* overall = &records.lists[RAC3_RANK_OVERALL];
        overall->column = source == STATS_RETAIL ? modes[OVERVIEW].rating : INDEX_POINTS;
        overall->next = reopen && source != STATS_NONE;
        records.generation = stats.generation;
        records.account = account;
        records.source = source;
        records.dirty = 1;
        records.page_count = COUNT(modes);
    }

    /* The facts are kept as the player reads them. */
    if (records.language != openrac_game_language) {
        records.language = openrac_game_language;
        records.dirty = 1;
    }

    /* Never substitute client-written data for a verified score. */
    if (source == STATS_RETAIL && stats.ladder_known
        && (!records.known || memcmp(records.row, stats.ladder, sizeof stats.ladder))) {
        memcpy(records.row, stats.ladder, sizeof records.row);
        records.known = records.dirty = 1;
    }

    /* A direct login without an index can still have local career ratings. */
    const int career = net_login.account > 0 && stats.career_known;
    if (career != records.career_known
        || (career && memcmp(records.career, stats.career, sizeof records.career))) {
        records.career_known = career;
        memcpy(records.career, stats.career, sizeof records.career);
        records.dirty = 1;
    }
}

/* A retail row is all 100 values. The launcher's verified projection can omit zero padding. */
static int read_values(reader* r, int32_t values[LADDER_VALUES]) {
    const int count = mp_net_rd_u8(r);
    if ((count != LADDER_VALUES && !(records.source != STATS_RETAIL && count == INDEX_VALUES))
        || r->n < (size_t)count * 4) {
        return 0;
    }

    for (int i = 0; i < count; ++i) {
        values[i] = mp_net_rd_i32(r);
    }

    /* Only the verified net-kill score can be negative among the nine columns. */
    if (records.source != STATS_RETAIL) {
        for (int i = 0; i < INDEX_VALUES; ++i) {
            if (i != INDEX_NET_KILLS && values[i] < 0) {
                return 0;
            }
        }

        return values[INDEX_WINS] <= values[INDEX_FINISHED];
    }

    return 1;
}

/* A column in screen 35's player table, excluding the city and the unused fields. */
static int player_column(int column) {
    return (column >= 1 && column <= 11) || (column >= 17 && column <= 64)
           || (column >= 66 && column <= 96);
}

/* Board zero is always the game's primary ranking. Clan scores come from ladder type 1,
 * columns 7..16 (L39_006DC228.c:2563-2571,2710-2716), never from player accounts. */
static int select_board(int id) {
    const int retail = records.source == STATS_RETAIL;
    const int clan = id == RAC3_RANK_CLANS || id >= RAC3_RANK_CLAN_STAT;
    int column;

    if (id == RAC3_RANK_OVERALL) {
        column = retail ? modes[OVERVIEW].rating : INDEX_POINTS;
    } else if (id >= RAC3_RANK_SIEGE && id <= RAC3_RANK_DEATHMATCH && retail) {
        column = modes[id].rating;
    } else if (id == RAC3_RANK_CLANS && retail) {
        column = 11; /* The top four members' overall rating. */
    } else if (clan && retail && id >= RAC3_RANK_CLAN_STAT + 7 && id <= RAC3_RANK_CLAN_STAT + 16) {
        column = id - RAC3_RANK_CLAN_STAT;
    } else if (!clan && id >= RAC3_RANK_PLAYER_STAT) {
        column = id - RAC3_RANK_PLAYER_STAT;
        if (retail ? !player_column(column) : column >= INDEX_VALUES) {
            return 0;
        }
    } else {
        return 0;
    }

    records.active = id < EXTRA_BOARD ? id : EXTRA_BOARD;
    rank_list* list = &records.lists[records.active];

    /* Alternate column sorts share a slot. The five main lists survive a tab change. */
    if (list->id != id || list->column != column) {
        *list = (rank_list){.id = id, .column = column, .clan = clan};
    }

    return 1;
}

/* A mode sort shows that mode's wins and losses, even when sorted by an objective. */
static const mode_columns* record_mode(const rank_list* list) {
    const int col = list->column;
    if (!list->clan) {
        for (int page = SIEGE; page <= DEATHMATCH; ++page) {
            const mode_columns* m = &modes[page];

            /* The game keeps ratings and suicides outside each mode's two runs. */
            if (col == m->rating || col == m->suicides || (col >= m->wins && col <= m->games)
                || (col >= m->avg_kills && col <= m->avg_suicides)) {
                return m;
            }
        }
    }

    return &modes[OVERVIEW];
}

/* Convert a selected score using its own units, including screen 35's scaled ratios. */
static void rank_score(openrac_front_rank* rank, const rank_list* list, const int32_t* v) {
    const int col = list->column;
    int scale = 1;

    if (records.source != STATS_RETAIL) {
        /* Draws are not itemised. Show wins out of games instead of claiming a loss count. */
        char wins[12], games[12];
        snprintf(wins, sizeof wins, "%d", v[INDEX_WINS]);
        snprintf(games, sizeof games, "%d", v[INDEX_FINISHED]);
        openrac_say_with(
            rank->record, sizeof rank->record, "{0}W/{1}G", (const char* const[]){wins, games, NULL}
        );
    } else {
        const mode_columns* m = record_mode(list);
        snprintf(rank->record, sizeof rank->record, "%d - %d", v[m->wins], v[m->losses]);

        /* The clan averages and power scores use hundredths too. */
        if (list->clan) {
            scale = col < 15 ? 100 : 10000;
        } else if (col == m->rating) {
            scale = 100;
        } else if (col == m->win_ratio || col == m->kill_ratio
                   || (col >= 69 && col != 89 && col != 92 && col != 95)) {
            scale = 10000;
        }
    }

    if (scale == 1) {
        snprintf(rank->score, sizeof rank->score, "%d", v[col]);
    } else {
        snprintf(rank->score, sizeof rank->score, "%.2f", (double)v[col] / scale);
    }
}

/* Read one complete row into scratch space. Keep all 64 bits of a player's key. */
static int read_rank(reader* r, const rank_list* list, openrac_front_rank* rank) {
    char name[33], clean[129];
    int32_t values[LADDER_VALUES] = {0};

    /* Position, account, then a length-prefixed UTF-8 name. */
    if (r->n < 12) {
        return 0;
    }

    rank->place = mp_net_rd_i32(r);
    rank->key = (uint64_t)(uint32_t)mp_net_rd_i32(r) << 32;
    rank->key |= (uint32_t)mp_net_rd_i32(r);

    if (rank->place < 1 || !rank->key || !mp_net_field(r, name, sizeof name)
        || !mp_text_clean(
            clean, (const uint8_t*)name, strlen(name), openrac_game_option("game_chat_filter", 1)
        )
        || strlen(clean) >= sizeof rank->name || !read_values(r, values)) {
        return 0;
    }

    mp_text_label(rank->name, sizeof rank->name, clean);
    rank_score(rank, list, values);

    /* A clan key must not open a player card with the same id. */
    if (list->clan) {
        rank->key |= UINT64_C(1) << 63;
    } else if (rank->key == (uint64_t)records.account) {
        rank->flags = OPENRAC_FRONT_SELF;
    }

    return 1;
}

/* Publish only a complete page, keeping the previous rows on malformed or refused replies. */
static void accept_page(rank_list* list, int slot, reader* r) {
    openrac_front_rank rows[LADDER_PAGE_MAX] = {0};
    const int start = list->next - 1;
    list->next = 0;
    list->loaded = 1;
    list->fetched = mp_net_host_ms();
    list->total = list->count; /* Stop automatic paging on a failed request. */

    if (!r || r->n < 5 || start < 0 || start > list->count) {
        return;
    }

    const int total = mp_net_rd_i32(r);
    const int count = mp_net_rd_u8(r);
    if (total < 0 || count > LADDER_PAGE_MAX || start + count > RANK_LIMIT
        || (count && start + count > total)) {
        return;
    }

    for (int i = 0; i < count; ++i) {
        /* Ties can extend from the preceding page. */
        if (!read_rank(r, list, &rows[i]) || rows[i].place > total
            || (i && rows[i].place < rows[i - 1].place)) {
            return;
        }
    }

    if (r->n) {
        return;
    }

    memcpy(rankings[slot] + start, rows, (size_t)count * sizeof rows[0]);
    /* A hub can answer the page even when its position lookup failed. */
    if (slot == RAC3_RANK_OVERALL) {
        for (int i = 0; i < count; ++i) {
            if (rows[i].flags & OPENRAC_FRONT_SELF) {
                records.rank = rows[i].place;
            }
        }
    }

    list->count = start + count;
    list->total = count ? total : list->count;
}

/* Requests are matched by mp_stats.c before the account prefix is stripped. */
void mp_front_stats_reply(const stats_request* request, reader* r) {
    int32_t account;
    if (request->source != records.source || mp_net_stats_source(&account) != records.source
        || account != records.account || request->generation != records.generation) {
        return;
    }

    /* The class zero page may belong to a tab that is no longer displayed. */
    if (request->op == STATS_LADDER_PAGE) {
        rank_list* list = &records.lists[records.requested_slot];

        /* The alternate sort slot may already have switched to a different stat. */
        if (list->next && list->column == get32(request->req + 0x18) && list->clan == request->type
            && list->next == get32(request->req + 0x20)) {
            accept_page(list, records.requested_slot, r);
        }

        return;
    }

    if (request->account != account) {
        return;
    }

    /* Failure releases the pending read too, without discarding the last good values. */
    if (request->op == STATS_LADDER_POSITION) {
        records.locating = 0;
    } else if (request->op == STATS_LADDER_READ) {
        records.reading = 0;
    }

    if (!r) {
        return;
    }

    /* Only the overall position appears on the player's card. */
    if (request->op == STATS_LADDER_POSITION && r->n == 8) {
        const int place = mp_net_rd_i32(r);
        const int total = mp_net_rd_i32(r);
        if (place >= 0 && place <= total) {
            records.rank = place;

            /* The menu can have an overall standing before the first page is opened. */
            if (!records.lists[RAC3_RANK_OVERALL].loaded) {
                records.lists[RAC3_RANK_OVERALL].total = total;
            }
        }
    } else if (request->op == STATS_LADDER_READ && r->n >= 5 && mp_net_rd_i32(r) == 0
               && !(records.source == STATS_RETAIL && stats.ladder_known)) {
        int32_t values[LADDER_VALUES] = {0};

        /* A missing row and a truncated reply have different meanings. */
        if (r->n == 1 && !r->p[0]) {
            personal_row(NULL);
        } else if (read_values(r, values) && !r->n) {
            personal_row(values);
        }
    }
}

/* There is no request id in a page reply. Leave a slot for Medius, respect its pending
 * reads and let the existing token bucket decide when another request can go out. */
static int can_ask(int op) {
    if (stats.count >= STATS_WAITS - 1 || stats.budget < 1) {
        return 0;
    }

    for (int i = 0; i < stats.count; ++i) {
        if (stats.wait[i].op == op) {
            return 0;
        }
    }

    return 1;
}

/* L39_006C69C0.c:287-313 requests descending scores, positions starting at one and row type zero.
 * Set flags before queueing because the launcher's selected index can reply synchronously. */
static void ask_pending(void) {
    rank_list* list = &records.lists[records.active];

    if (records.read && can_ask(STATS_LADDER_READ)) {
        uint8_t query[0x20] = {0};
        records.read = 0;
        records.reading = 1;
        put32(query + 0x18, records.account);
        mp_net_stats_ask(STATS_LADDER_READ, 0, 0, query, sizeof query, records.account);
    }

    if (records.position && can_ask(STATS_LADDER_POSITION)) {
        uint8_t query[0x24] = {0};
        records.position = 0;
        records.locating = 1;
        put32(query + 0x18, records.account);
        put32(query + M_BODY, records.lists[RAC3_RANK_OVERALL].column);
        put32(query + 0x20, 1);
        mp_net_stats_ask(STATS_LADDER_POSITION, 0, 0, query, sizeof query, records.account);
    }

    if (list->next && can_ask(STATS_LADDER_PAGE)) {
        uint8_t query[0x28] = {0};
        records.requested_slot = records.active;
        put32(query + 0x18, list->column);
        put32(query + M_BODY, 1);
        put32(query + 0x20, list->next);
        const int left = RANK_LIMIT - list->next + 1;
        put32(query + 0x24, left < LADDER_PAGE_MAX ? left : LADDER_PAGE_MAX);
        mp_net_stats_ask(STATS_LADDER_PAGE, 0, list->clan, query, sizeof query, 0);
    }
}

/* The online menu also shows the player's position and wins. Prime them once per login. */
static void request_personal(int refresh) {
    const int64_t now = mp_net_host_ms();
    if (records.started && !refresh && now - records.requested < CACHE_MS) {
        return;
    }

    records.started = 1;
    records.requested = now;
    /* The last successful retail upload is already the authoritative local row. */
    records.read = !records.reading && !(records.source == STATS_RETAIL && stats.ladder_known);
    records.position = !records.locating;
}

void rac3_front_records_command(const openrac_front_command* command) {
    const int ranks = command->kind == OPENRAC_FRONT_DO_RANKS;
    const int refresh = command->kind == OPENRAC_FRONT_DO_REFRESH;

    /* Once another screen opens an index announcement need not fetch the ranking. */
    if (command->kind == OPENRAC_FRONT_DO_OPENED && command->id != OPENRAC_FRONT_STATS) {
        records.viewing = 0;
        return;
    }

    if (!ranks
        && (command->id != OPENRAC_FRONT_STATS
            || (!refresh && command->kind != OPENRAC_FRONT_DO_OPENED))) {
        return;
    }

    sync_records();
    if (!ranks) {
        records.viewing = 1;
    }

    if (records.source == STATS_NONE) {
        return;
    }

    const int id = ranks     ? command->id
                   : refresh ? records.lists[records.active].id
                             : RAC3_RANK_OVERALL;
    const int first = ranks ? command->value : 1;
    if (first <= 0 || first > RANK_LIMIT || !select_board(id)) {
        return;
    }

    rank_list* list = &records.lists[records.active];
    if (!ranks) {
        request_personal(refresh);
    }

    /* A cursor near the bottom repeats DO_RANKS on every frame until the page arrives. */
    if (!list->next) {
        if (first == 1
            && (refresh || !list->loaded || mp_net_host_ms() - list->fetched >= CACHE_MS)) {
            list->next = 1;
        } else if (first == list->count + 1 && list->count < list->total) {
            list->next = first;
        }
    }

    ask_pending();
}

void rac3_front_fill_records(openrac_front_state* state) {
    sync_records();

    /* Leave the game browser's shared searching flag alone. */
    if (records.source != STATS_NONE) {
        /* Results can change the standings inside the cache interval. Keep showing the
         * current lists until the player enters STATS again. */
        if (state->stage == OPENRAC_FRONT_STAGE_RESULTS) {
            records.results = 1;
        } else if (state->stage == OPENRAC_FRONT_STAGE_MENU && records.results) {
            records.results = 0;
            for (int i = 0; i < COUNT(records.lists); ++i) {
                records.lists[i].loaded = 0;
            }

            request_personal(1);
        } else if (!records.started
                   && (records.viewing || state->stage == OPENRAC_FRONT_STAGE_MENU)) {
            request_personal(0);
        }

        ask_pending();
    }

    if (records.dirty) {
        build_facts();
    }

    const rank_list* list = &records.lists[records.active];
    state->me.games = records.games;
    state->me.wins = records.wins;
    state->me.rank = records.rank;
    state->losses = records.losses;
    state->facts = records.facts;
    state->fact_count = records.count;
    /* The language can change between two frames. */
    static const char* names[COUNT(pages)];

    for (int page = 0; page < COUNT(pages); ++page) {
        names[page] = openrac_say(pages[page]);
    }

    state->fact_pages = names;
    state->fact_page_count = records.page_count;
    state->ranks = rankings[records.active];
    state->rank_count = list->count;
    state->ladder_size = list->total;

    if (records.source != STATS_NONE) {
        const int retail = records.source == STATS_RETAIL;
        static openrac_front_board boards[COUNT(retail_boards)];
        const openrac_front_board* own = retail ? retail_boards : verified_boards;

        for (int i = 0; i < (retail ? COUNT(retail_boards) : COUNT(verified_boards)); ++i) {
            boards[i] = own[i];
            boards[i].name = openrac_say(own[i].name);
        }

        state->boards = boards;
        state->board_count = retail ? COUNT(retail_boards) : COUNT(verified_boards);

        for (int n = 0; n < state->board_count; ++n) {
            state->board = state->boards[n].id == list->id ? n : state->board;
        }
    }
}
