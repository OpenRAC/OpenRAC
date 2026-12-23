/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The scoreboard shown during a match, for more players than the disc's eight: the best scores,
 * eight to a page. PAL alone: it replaces func_L39_005DF510 and each map's copy of it as one set.
 * NTSC-U keeps the original builder and its eight players. */
#include <stdint.h>

#include "mp/game_protos.h"
#include "mp_log.h"
#include "mp_menus.h"
#include "mp_net_internal.h"
#include "mp_room.h"
#include "mp_wide.h"
#include "mpui/scoreboard.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/mp_ui.h"
#include "openrac/openrac_mod.h"

#if defined(RAC3_PAL) && defined(RAC3_WIDE_LIVE_SCORES)

/* A slot's name in the game's settings, 16 bytes each. */
#define SETTINGS_NAME 0x000u

/* The game's records of a team and of a player on the board, as its builder leaves them for
 * func_L39_005DF8F8. */
typedef struct {
    gaddr label;
    int32_t score, deaths, differential, team;
    gaddr first;
} live_group;

typedef struct {
    gaddr name;
    int32_t score, deaths, differential, slot, team;
    gaddr next;
} live_player;

_Static_assert(sizeof(live_group) == 0x18 && sizeof(live_player) == 0x1C, "HUD record stride");
_Static_assert(MPUI_SCORE_LIMIT == RAC3_ROOM_MAX, "HUD input limit");

/* Ranks the players of the map and writes one page of them to the eight teams at `a` and the eight
 * players at `b`, the caller's stack. `team_name` is the map's own. Returns the teams written. */
static int live_scores(gaddr a, gaddr b, int (*team_name)(int)) {
    const gaddr gs = GREF(gaddr, GAME_SETTINGS);
    if (!gs) {
        return 0;
    }
    const int teams = GREF(uint8_t, gs + 0x19Du) != 0;
    const int ctf = GREF(int32_t, gs + 0x180u) == 1;
    mpui_score rows[MPUI_SCORE_LIMIT];
    int count = 0;
    for (int i = 0; i < rac3_mp_wide_slots() && i < MPUI_SCORE_LIMIT; i++) {
        const gaddr hero = rac3_mp_wide_player(i);
        if (!hero) {
            continue;
        }
        const int team = GREF(int32_t, hero + 0x2548u);
        if (teams && (team < 0 || team >= MPUI_PAGE_SIZE)) {
            if (mp_net_log()) {
                rac3_mp_log("[info] rac3: ui drop=live-score slot=%d team=%d\n", i, team);
            }
            continue;
        }
        mpui_score row = {.slot = i, .team = team};
        if (ctf) {
            uint8_t captures = 0, returns = 0;
            rac3_mp_wide_mode_copy(0x48u, i, 1, &captures, 1);
            rac3_mp_wide_mode_copy(0x50u, i, 1, &returns, 1);
            row.score = captures;
            row.deaths = returns;
        } else {
            int16_t pair[2] = {0}, suicides = 0;
            rac3_mp_wide_mode_copy(0x18u, i, 1, (uint8_t*)pair, 1);
            rac3_mp_wide_mode_copy(0x198u, i, 1, (uint8_t*)&suicides, 1);
            row.score = pair[0] - suicides;
            row.deaths = pair[1];
        }
        rows[count++] = row;
    }

    /* The game asks for the board only while it is shown. */
    static mpui_score_clock board;
    const int pages = (count + MPUI_PAGE_SIZE - 1) / MPUI_PAGE_SIZE;
    struct openrac_match_hud* hud = &openrac_online.hud;
    const openrac_input* input = openrac_mp_ui_input();
    const uint32_t tick = input ? input->tick : 0;
    if (tick - hud->score_tick > 1u) {
        hud->score_step = 0;
    }
    hud->score_tick = tick;
    hud->score_pages = pages;
    const unsigned page = mpui_score_turn(
        &board, GREF(uint32_t, NET_BLOCK + 0x128u), (unsigned)pages, hud->score_step
    );
    hud->score_step = 0;
    const mpui_score_page visible = mpui_live_page(rows, count, teams, page);
    live_group* heads = (live_group*)G(a);
    live_player* players = (live_player*)G(b);
    for (int i = 0; i < visible.group_count; i++) {
        const mpui_score total = visible.groups[i];
        const int first = visible.first[i], end = first + visible.length[i];
        heads[i] = (live_group){teams ? (gaddr)team_name(total.team) : 0,
                                total.score,
                                total.deaths,
                                total.score - total.deaths,
                                total.team,
                                b + (gaddr)first * sizeof(live_player)};
        for (int j = first; j < end; j++) {
            const mpui_score p = visible.players[j];
            const gaddr next = j + 1 == end ? 0 : b + (gaddr)(j + 1) * sizeof(live_player);
            players[j] = (live_player){rac3_mp_wide_settings(SETTINGS_NAME, p.slot),
                                       p.score,
                                       p.deaths,
                                       p.score - p.deaths,
                                       p.slot,
                                       p.team,
                                       next};
        }
    }
    return visible.group_count;
}

/* Each map has its own team text lookup as well as its own builder. */
#define LIVE_BOARD(builder, label)                                                                 \
    int builder(int a, int b) {                                                                    \
        return live_scores((gaddr)a, (gaddr)b, label);                                             \
    }

LIVE_BOARD(mp_func_L39_005DF510, mp_func_L39_0066C7D8)
LIVE_BOARD(mp_func_L40_004B1BF8, mp_func_L40_005400C8)
LIVE_BOARD(mp_func_L41_004B3D10, mp_func_L41_00542290)
LIVE_BOARD(mp_func_L42_004A95E8, mp_func_L42_00537B68)
LIVE_BOARD(mp_func_L43_004A6D80, mp_func_L43_00535250)
LIVE_BOARD(mp_func_L44_004A60D0, mp_func_L44_00534650)
LIVE_BOARD(mp_func_L45_004A3968, mp_func_L45_00531E38)
LIVE_BOARD(mp_func_L46_004A3960, mp_func_L46_00531690)
LIVE_BOARD(mp_func_L47_004A61E0, mp_func_L47_00533F10)
LIVE_BOARD(mp_func_L48_004A54E0, mp_func_L48_00533210)
LIVE_BOARD(mp_func_L49_004A4E60, mp_func_L49_00532B90)
LIVE_BOARD(mp_func_L50_004C2BF8, mp_func_L50_005510C8)
LIVE_BOARD(mp_func_L51_004C4D10, mp_func_L51_00553290)
LIVE_BOARD(mp_func_L52_004BA5E8, mp_func_L52_00548B68)
LIVE_BOARD(mp_func_L53_004B7D80, mp_func_L53_00546250)
#undef LIVE_BOARD
#endif
