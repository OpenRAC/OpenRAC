/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Ranking and paging for a fixed-size HUD. Keep the full scores separate from the
 * page so a team crossing a page boundary keeps its total and its heading. */
#pragma once

#include <stdint.h>

enum {
    MPUI_SCORE_LIMIT = 24,
    MPUI_PAGE_SIZE = 8
};

typedef struct {
    int slot, team, score, deaths;
} mpui_score;

/* Live team members are ordered by differential. Results put the winner first,
 * then sort each group by net score and fewer deaths. A negative winner disables
 * grouping for ties and individual games. Equal scores retain slot order. */
static inline int mpui_ranks_before(mpui_score a, mpui_score b, int winner, int differential) {
    if (winner >= 0 && a.team != b.team) {
        return a.team == winner || (b.team != winner && a.team < b.team);
    }
    /* Returns break a tie in captures in the higher player's favour. */
    if (differential == 2) {
        return a.score > b.score || (a.score == b.score && a.deaths > b.deaths);
    }
    if (differential) {
        return a.score - a.deaths > b.score - b.deaths;
    }
    return a.score > b.score || (a.score == b.score && a.deaths < b.deaths);
}

static inline void mpui_rank(mpui_score* rows, int count, int winner, int differential) {
    for (int i = 1; i < count; i++) {
        const mpui_score pick = rows[i];
        int j = i;
        while (j && mpui_ranks_before(pick, rows[j - 1], winner, differential)) {
            rows[j] = rows[j - 1];
            j--;
        }
        rows[j] = pick;
    }
}

typedef struct {
    mpui_score groups[MPUI_PAGE_SIZE], players[MPUI_PAGE_SIZE];
    int first[MPUI_PAGE_SIZE], length[MPUI_PAGE_SIZE];
    int group_count, player_count;
} mpui_score_page;

/* The live HUD normally rotates every four seconds. Start a full interval
 * at the selected page after a manual turn. All split views use one page. */
typedef struct {
    uint32_t changed;
    unsigned page, pages;
} mpui_score_clock;

static inline unsigned mpui_score_turn(
    mpui_score_clock* clock, uint32_t now, unsigned pages, int step
) {
    if (!pages || pages > MPUI_SCORE_LIMIT / MPUI_PAGE_SIZE) {
        clock->pages = 0;
        return 0;
    }
    if (pages != clock->pages || now < clock->changed) {
        clock->page = now / 4000u % pages;
        clock->changed = now - now % 4000u;
        clock->pages = pages;
    }
    if (step) {
        clock->page = (clock->page + (step < 0 ? pages - 1 : 1)) % pages;
        clock->changed = now;
    } else {
        const unsigned elapsed = (now - clock->changed) / 4000u;
        clock->page = (clock->page + elapsed) % pages;
        clock->changed += 4000u * elapsed;
    }
    return clock->page;
}

/* The caller has space for eight group heads, eight players and sixteen printed
 * lines. Individual games use one invisible group per player, including slot 23. */
static inline mpui_score_page mpui_live_board(
    mpui_score* rows, int count, int teams, unsigned page, int flags
) {
    mpui_score_page out = {{{0, 0, 0, 0}}, {{0, 0, 0, 0}}, {0}, {0}, 0, 0};
    if (count <= 0 || count > MPUI_SCORE_LIMIT) {
        return out;
    }
    mpui_score totals[MPUI_SCORE_LIMIT];
    int groups = 0;
    for (int i = 0; i < count; i++) {
        const int team = teams ? rows[i].team : rows[i].slot;
        if (team < 0 || team >= (teams ? MPUI_PAGE_SIZE : MPUI_SCORE_LIMIT)) {
            continue;
        }
        int g = 0;
        while (g < groups && totals[g].team != team) {
            g++;
        }
        if (g == groups) {
            const mpui_score total = {0, team, 0, 0};
            totals[groups++] = total;
        }
        totals[g].score += rows[i].score;
        totals[g].deaths += rows[i].deaths;
    }
    mpui_rank(totals, groups, -1, flags ? 2 : 0);
    mpui_rank(rows, count, -1, flags ? 2 : teams);
    const unsigned pages = ((unsigned)count + MPUI_PAGE_SIZE - 1) / MPUI_PAGE_SIZE;
    int skip = (int)(page % pages) * MPUI_PAGE_SIZE;
    for (int g = 0; g < groups && out.player_count < MPUI_PAGE_SIZE; g++) {
        const int start = out.player_count;
        for (int i = 0; i < count && out.player_count < MPUI_PAGE_SIZE; i++) {
            if ((teams ? rows[i].team : rows[i].slot) == totals[g].team) {
                if (skip) {
                    skip--;
                } else {
                    out.players[out.player_count++] = rows[i];
                }
            }
        }
        if (start != out.player_count) {
            const int k = out.group_count++;
            out.groups[k] = totals[g];
            out.first[k] = start;
            out.length[k] = out.player_count - start;
        }
    }
    return out;
}

/* The disc's original page builder ranks team rows by differential. */
static inline mpui_score_page mpui_live_page(
    mpui_score* rows, int count, int teams, unsigned page
) {
    return mpui_live_board(rows, count, teams, page, 0);
}
