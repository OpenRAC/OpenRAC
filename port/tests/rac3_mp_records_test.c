/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Screen 35's columns and class zero reads through the network core's offline fixture. */
#undef NDEBUG
#include <assert.h>

#include "mp_front_parts.h"
#include "mp_net_internal.h"

static openrac_front_state state;
static openrac_transport* offline;
static uint8_t packet[LINK_FRAME_MAX];
static size_t used;

/* One frame with no information left by the preceding frame. */
static void fill(void) {
    state = (openrac_front_state){0};
    rac3_front_fill_records(&state);
    assert(!lobby_queued);
}

/* Switch logins without changing the fixture's transport address. */
static void login(int account, int verified) {
    mp_net_stats_forget();
    memset(&hub, 0, sizeof hub);
    memset(&srv, 0, sizeof srv);
    net_login = (struct net_login_state){.account = account};
    hub.stream = offline;
    hub.login = LOGIN_READY;
    hub.verified_index = verified;
    stats.budget = STATS_BURST;
    stats.budget_ms = 0;
    fill();
}

/* Select a value by page, heading and label, as the screen does. */
static const char* value(int page, const char* heading, const char* label) {
    const char* group = "";
    for (int i = 0; i < state.fact_count; ++i) {
        const openrac_front_fact* f = state.facts + i;
        if (f->page != page) {
            continue;
        }

        if (!f->value[0]) {
            group = f->label;
        } else if (!strcmp(heading, group) && !strcmp(label, f->label)) {
            return f->value;
        }
    }

    return "";
}

/* All populated slots differ so a shifted column cannot give the expected result. */
static void test_retail(void) {
    login(42, 0);
    assert(!state.fact_count && !state.rank_count && state.me.games == -1);
    for (int i = 0; i < LADDER_VALUES; ++i) {
        put32(stats.ladder + 4 * i, i);
    }

    put32(stats.ladder + 8 * 4, 15789);
    put32(stats.ladder + 83 * 4, 17200);
    stats.ladder_known = 1;
    const float ratings[] = {1501, 1502, 1503, 1504, 51, 52, 53, 54};
    memcpy(stats.career, ratings, sizeof ratings);
    stats.career_known = 1;
    fill();
    assert(state.me.games == 11 && state.me.wins == 2 && state.losses == 3);
    /* 90 player columns, two clan counters and eight ratings, under 25 headings. */
    int figures = 0;
    for (int i = 0; i < state.fact_count; ++i) {
        figures += state.facts[i].value[0] != 0;
    }

    assert(figures == 100 && state.fact_count == 125);
    assert(state.fact_page_count == 6 && !strcmp(state.fact_pages[2], "CTF"));
    assert(!strcmp(value(0, "RECORD", "Kill/death ratio"), "1.58"));
    assert(!strcmp(value(0, "CLAN GAMES", "Wins"), "13"));
    assert(!strcmp(value(1, "RECORD", "Nodes taken"), "45"));
    assert(!strcmp(value(1, "RECORD", "Base damage"), "44"));
    assert(!strcmp(value(2, "RECORD", "Flags captured"), "62"));
    assert(!strcmp(value(2, "RECORD", "Flags saved"), "63"));
    assert(!strcmp(value(2, "PER GAME", "Flags captured"), "1.72"));
    assert(!strcmp(value(3, "RECORD", "Suicides"), "68"));
    assert(!strcmp(value(0, "CAREER", "Skill rating"), "1504.00"));
    assert(!strcmp(value(1, "CAREER", "Skill rating"), "1501.00"));
    assert(!strcmp(value(2, "CAREER", "Rating uncertainty"), "53.00"));
    assert(!strcmp(value(3, "CAREER", "Skill rating"), "1502.00"));
    assert(!strcmp(value(4, "N60 STORM", "Kills"), "21"));
    assert(!strcmp(value(4, "N60 STORM", "Deaths"), "20"));
    assert(!strcmp(value(4, "WRENCH", "Kills"), "37"));
    assert(!strcmp(value(5, "TEAM SQUATS", "Team squats"), "95"));
    const openrac_front_fact* facts = state.facts;
    fill();
    assert(facts == state.facts && !stats.count);

    /* A write by the game and a bad career float affect only the changed values. */
    put32(stats.ladder + 8, 9);
    put32(stats.career, 0x7FC00000);
    fill();
    assert(state.me.wins == 9 && !*value(1, "CAREER", "Skill rating"));
    assert(!strcmp(value(2, "CAREER", "Skill rating"), "1503.00"));
}

/* Write a big-endian packet field. */
static void word(int n) {
    assert(used + 4 <= sizeof packet);
    for (int i = 3; i >= 0; --i) {
        packet[used++] = (uint8_t)((uint32_t)n >> (8 * i));
    }
}

/* A real hub packet has the account prefix only on reads and position replies. */
static void answer(int op) {
    reader input = {packet, used};
    mp_net_stats_answer(op, &input);
    used = 0;
    fill();
}

/* The screen requests the next row by count, including rows tied for first place. */
static void page(int total, int first, int count) {
    word(total);
    packet[used++] = (uint8_t)count;
    for (int i = 0; i < count; ++i) {
        word(first == 1 ? 1 : first + i);
        word(0);
        word(41 + first + i);
        packet[used++] = 0;
        packet[used++] = 1;
        packet[used++] = 'A' + i;
        packet[used++] = LADDER_VALUES;
        for (int j = 0; j < LADDER_VALUES; ++j) {
            word(j * 100);
        }
    }
}

/* Use the public command interface for every page. */
static void command(int kind, int id, int first) {
    const openrac_front_command event = {.kind = kind, .id = id, .value = first};
    rac3_front_records_command(&event);
}

/* Opening, automatic paging, tab changes and a forced refresh share the same budget. */
static void test_pages(void) {
    login(42, 0);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_FIND, 0);
    assert(!stats.count);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    assert(stats.count == 3 && stats.wait[0].cls == 0 && stats.wait[1].cls == 0);
    assert(stats.wait[2].op == STATS_LADDER_PAGE && stats.wait[2].cls == 0);
    assert(get32(stats.wait[2].req + 0x18) == 1 && get32(stats.wait[2].req + M_BODY) == 1);
    assert(
        get32(stats.wait[2].req + 0x20) == 1 && get32(stats.wait[2].req + 0x24) == LADDER_PAGE_MAX
    );
    command(OPENRAC_FRONT_DO_REFRESH, OPENRAC_FRONT_STATS, 0);
    word(0);
    word(42);
    word(1);
    word(3);
    answer(STATS_LADDER_POSITION);
    assert(state.me.rank == 1 && state.ladder_size == 3);
    word(0);
    word(42);
    word(0);
    packet[used++] = LADDER_VALUES;
    for (int i = 0; i < LADDER_VALUES; ++i) {
        word(i);
    }
    answer(STATS_LADDER_READ);
    assert(state.me.games == 11 && state.losses == 3);
    page(3, 1, 2);
    answer(STATS_LADDER_PAGE);
    assert(state.ladder_size == 3 && state.rank_count == 2 && !stats.count);
    assert(state.ranks[0].flags == OPENRAC_FRONT_SELF && state.ranks[0].key == 42);
    assert(!strcmp(state.ranks[1].score, "1.00") && !strcmp(state.ranks[1].record, "200 - 300"));
    assert(state.ranks[1].place == 1);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    command(OPENRAC_FRONT_DO_RANKS, 0, 2);
    command(OPENRAC_FRONT_DO_RANKS, 0, 4);
    assert(!stats.count);

    for (int frame = 0; frame < 100; ++frame) {
        command(OPENRAC_FRONT_DO_RANKS, 0, 3);
        fill();
    }
    assert(stats.count == 1 && get32(stats.wait[0].req + 0x20) == 3);
    page(3, 3, 1);
    answer(STATS_LADDER_PAGE);
    assert(state.rank_count == 3 && state.ranks[2].place == 3 && state.ranks[0].key == 42);

    /* These are the first stat ids in the siege, CTF, deathmatch and clan tables. */
    const int columns[] = {1, 17, 19, 18, 11};
    for (int id = RAC3_RANK_SIEGE; id <= RAC3_RANK_CLANS; ++id) {
        command(OPENRAC_FRONT_DO_RANKS, id, 1);
        assert(stats.count == 1 && get32(stats.wait[0].req + 0x18) == columns[id]);
        assert(stats.wait[0].type == (id == RAC3_RANK_CLANS));
        page(1, 1, 1);
        answer(STATS_LADDER_PAGE);
        assert(state.rank_count == 1);
        assert(state.boards[state.board].id == id);
        if (id == RAC3_RANK_CLANS) {
            assert(state.boards[state.board].clans);
            assert(!state.ranks[0].flags && state.ranks[0].key != 42);
        }
    }

    command(OPENRAC_FRONT_DO_RANKS, 0, 1);
    fill();
    assert(!stats.count && state.rank_count == 3);
    stats.budget = 0;
    command(OPENRAC_FRONT_DO_REFRESH, OPENRAC_FRONT_STATS, 0);
    assert(!stats.count);
    stats.budget = 3;
    fill();
    assert(stats.count == 3);
    page(0, 1, 0);
    answer(STATS_LADDER_PAGE);
    assert(!state.rank_count && !state.ladder_size);
}

/* A verified read can come from the direct server, including a short nine-column row. */
static void test_verified(void) {
    login(42, 0);
    hub.stream = NULL;
    net_login.direct = 1;
    srv.stream = offline;
    srv.login = LOGIN_READY;
    srv.session = 71;
    srv.account = 42;
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    assert(!stats.count);
    srv.verified_index = 1;
    fill();
    assert(stats.count == 3 && stats.wait[0].account == 42 && srv.out[4] == PACKET_STATS);
    assert(!get32(stats.wait[2].req + 0x18));
    const int values[] = {200, 12, 8, 30, 15, 4, 26, 2, 3661};
    word(0);
    word(42);
    word(0);
    packet[used++] = 9;
    for (int i = 0; i < 9; ++i) {
        word(values[i]);
    }
    answer(STATS_LADDER_READ);
    assert(state.me.games == 12 && state.me.wins == 8 && state.losses < 0);
    assert(!strcmp(value(0, "RANKED GAMES", "Time played"), "1 h 01 min 01 s"));
    assert(!strcmp(value(0, "RANKED GAMES", "Kill/death ratio"), "2.00"));
    assert(!strcmp(value(0, "RANKED GAMES", "Kills minus suicides"), "26"));
    assert(!*value(1, "RECORD", "Wins"));
    page(2, 1, 1);
    answer(STATS_LADDER_PAGE);
    assert(state.rank_count == 0); /* More wins than games. */
    login(0, 1);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    fill();
    assert(!state.fact_count && !state.me.rank && !stats.count && !state.rank_count);
}

/* The selected launcher gives a synchronous, compact page with no Medius envelope. */
static void test_selected(const char** reply, const char* sent) {
    login(42, 0);
    *reply = "1";
    mp_net_profile_load(42, 0);
    *reply = "0000000101"
             "00000001000000000000002a00014109"
             "000000c80000000c000000080000001e0000000f000000040000001a0000000200000e4d";
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_OVERALL, 1);
    fill();
    assert(!strcmp(sent, "rank2 3 0 0 1 1 32"));
    assert(!stats.count && state.me.rank == 1 && state.rank_count == 1);
    assert(!strcmp(state.ranks[0].score, "200") && !strcmp(state.ranks[0].record, "8W/12G"));
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_CLANS, 1);
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_CTF, 1);
    assert(!strcmp(sent, "rank2 3 0 0 1 1 32"));
    *reply = NULL;
}

/* An index announcement or new login must discard outstanding reads of the old schema. */
static void test_reconnect(void) {
    login(42, 0);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    hub.verified_index = 1;
    fill();
    word(0);
    word(42);
    word(7);
    word(10);
    answer(STATS_LADDER_POSITION);
    assert(!state.me.rank && stats.count == 3 && stats.wait[2].source == STATS_VERIFIED);

    /* The next login uses the same account and connection. */
    mp_net_profile_load(42, 0);
    fill();
    word(0);
    word(42);
    word(4);
    word(8);
    answer(STATS_LADDER_POSITION);
    assert(!state.me.rank && !state.ladder_size);
    login(42, 0);
    state.stage = OPENRAC_FRONT_STAGE_MENU;
    rac3_front_fill_records(&state);
    assert(stats.count == 2 && stats.wait[0].op == STATS_LADDER_READ);

    /* The game uploaded its final score after the menu requested the old one. */
    put32(stats.ladder + 11 * 4, 22);
    stats.ladder_known = 1;
    word(0);
    word(42);
    word(0);
    packet[used++] = 0;
    answer(STATS_LADDER_READ);
    assert(state.me.games == 22);
}

/* Secondary sorts must not replace the five main lists or access unused columns. */
static void test_sorts(void) {
    login(42, 0);
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_PLAYER_STAT + 65, 1);
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_CLAN_STAT + 17, 1);
    command(OPENRAC_FRONT_DO_RANKS, -1, 1);
    assert(!stats.count);
    /* Screen 35 has 90 player sorts and ten clan sorts. The gaps have no text id. */
    int sorts = 0;
    for (int clan = 0; clan <= 1; ++clan) {
        const int base = clan ? RAC3_RANK_CLAN_STAT : RAC3_RANK_PLAYER_STAT;
        for (int column = 0; column < LADDER_VALUES; ++column) {
            /* Let a full second of the real token bucket elapse between category choices. */
            stats.budget_ms = mp_net_host_ms() - 1000;
            mp_net_stats_pump();
            command(OPENRAC_FRONT_DO_RANKS, base + column, 1);

            if (!stats.count) {
                continue;
            }

            assert(stats.count == 1 && stats.wait[0].type == clan);
            assert(get32(stats.wait[0].req + 0x18) == column);
            page(1, 1, 1);
            answer(STATS_LADDER_PAGE);
            assert(state.rank_count == 1);

            /* A weapon kill, CTF objective and clan ratio have different units. */
            if (!clan && column == 21) {
                assert(!strcmp(state.ranks[0].score, "2100"));
            } else if (!clan && column == 62) {
                assert(!strcmp(state.ranks[0].record, "5400 - 5500"));
            } else if (clan && column == 16) {
                assert(!strcmp(state.ranks[0].score, "0.16"));
            }

            ++sorts;
        }

        assert(sorts == (clan ? 100 : 90));
    }
}

/* A zero-filled verified row means no record. After the results screen ask once again. */
static void test_return(void) {
    login(42, 1);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    word(0);
    word(42);
    word(0);
    packet[used++] = LADDER_VALUES;
    for (int i = 0; i < LADDER_VALUES; ++i) {
        word(0);
    }

    answer(STATS_LADDER_READ);
    page(0, 1, 0);
    answer(STATS_LADDER_PAGE);
    mp_net_stats_refused(1);
    assert(!state.fact_count && !state.rank_count && !stats.count);
    state.stage = OPENRAC_FRONT_STAGE_RESULTS;
    rac3_front_fill_records(&state);
    state.stage = OPENRAC_FRONT_STAGE_MENU;
    rac3_front_fill_records(&state);
    rac3_front_fill_records(&state);
    assert(stats.count == 2);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    assert(stats.count == 3 && stats.wait[2].op == STATS_LADDER_PAGE);
}

/* An almost full queue leaves the last slot to the game. Two boards cannot share a reply. */
static void test_queue(void) {
    login(42, 0);
    for (int account = 1; account < STATS_WAITS; ++account) {
        mp_net_stats_ask(STATS_CAREER_READ, 0, 0, NULL, 0, account);
    }

    stats.budget = 1;
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    assert(stats.count == STATS_WAITS - 1 && stats.wait[0].account == 1);
    login(42, 0);
    stats.budget = 1;
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_CLANS, 1);
    assert(stats.count == 1 && stats.budget < 1);
    assert(hub.out_len > 6 && hub.out[4] == PACKET_STATS && hub.out[5] == STATS_LADDER_PAGE);
    reader request = {hub.out + 6, hub.out_len - 6};
    char family[32];
    assert(mp_net_field(&request, family, sizeof family) && !strcmp(family, NET_FAMILY));
    assert(mp_net_rd_i32(&request) == 1 && mp_net_rd_u8(&request) == 11);
    assert(mp_net_rd_u8(&request) == 1 && mp_net_rd_i32(&request) == 1);
    assert(mp_net_rd_u8(&request) == LADDER_PAGE_MAX && !request.n);

    /* Switching before the answer queues the new selection until a token arrives. */
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_SIEGE, 1);
    page(1, 1, 1);
    answer(STATS_LADDER_PAGE);
    assert(!stats.count && !state.rank_count);
    stats.budget_ms -= 1000;
    mp_net_stats_pump();
    fill();
    assert(stats.count == 1 && get32(stats.wait[0].req + 0x18) == 17);
    page(1, 1, 1);
    answer(STATS_LADDER_PAGE);
    assert(state.rank_count == 1 && !strcmp(state.ranks[0].score, "17.00"));
    command(OPENRAC_FRONT_DO_RANKS, RAC3_RANK_CLANS, 1);
    fill();
    assert(!stats.count && state.rank_count == 1 && !strcmp(state.ranks[0].score, "11.00"));
}

/* Do not publish part of a malformed reply or retry a refusal on every frame. */
static void test_failures(void) {
    login(42, 0);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    page(2, 1, 2);
    --used;
    answer(STATS_LADDER_PAGE);
    assert(!state.rank_count && !state.ladder_size);
    mp_net_stats_refused(1);
    stats.wait[0].since_ms -= STATS_GIVE_UP_MS + 1;
    mp_net_stats_pump();
    fill();
    assert(!stats.count && !state.fact_count && !state.me.rank);
    command(OPENRAC_FRONT_DO_OPENED, OPENRAC_FRONT_STATS, 0);
    assert(!stats.count);
}

/* Run these in their own instance of the network core. */
int test_front_records(openrac_transport* stream, const char** reply, const char* sent) {
    offline = stream;
    test_retail();
    test_pages();
    test_verified();
    test_selected(reply, sent);
    test_reconnect();
    test_sorts();
    test_return();
    test_queue();
    test_failures();
    puts("9 record and ranking tests passed, 100 facts and 100 sorts");
    return 0;
}
