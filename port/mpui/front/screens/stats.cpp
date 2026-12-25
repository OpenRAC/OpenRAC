// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// STATS: the player's record, a tab for each mode, and the ranking.

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// A row of the record: a section's heading, or one or two figures.
struct Line {
    bool heading = false;
    std::array<const openrac_front_fact*, 2> facts{};
};

// A fact with no value names the section that follows it.
bool is_heading(const openrac_front_fact& fact) {
    return fact.value[0] == 0;
}

// The record of one page: its first facts as large tiles, the others in two columns of rows.
void draw_record(Front& front, Area body, int page) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    std::vector<const openrac_front_fact*> facts;

    for (int n = 0; n < state.fact_count; ++n) {
        if (state.facts[n].page == page) {
            facts.push_back(&state.facts[n]);
        }
    }

    if (facts.empty()) {
        const Area box = draw_box(ui, body);
        paint.text(
            box,
            has(front.state().me, OPENRAC_FRONT_GUEST)
                ? say("Sign in with the launcher to keep a record")
                : say("Play a game and your record starts here"),
            kBodyText,
            theme::kMuted,
            Align::CENTRE
        );
        return;
    }

    // The first section's first four figures stand large over the rest, when it has as many.
    constexpr std::size_t kTiles = 4;
    std::vector<const openrac_front_fact*> tiles;
    std::vector<Line> lines;
    std::size_t opening = 0;

    for (const openrac_front_fact* fact : facts) {
        if (!is_heading(*fact)) {
            ++opening;
        } else if (opening > 0) {
            break;
        }
    }

    const std::size_t large = opening >= kTiles ? kTiles : 0;

    for (const openrac_front_fact* fact : facts) {
        if (is_heading(*fact)) {
            // A section whose figures all stand above leaves no heading behind.
            if (!lines.empty() && lines.back().heading) {
                lines.pop_back();
            }

            lines.push_back({true, {fact, nullptr}});
        } else if (tiles.size() < large) {
            tiles.push_back(fact);
        } else if (!lines.empty() && !lines.back().heading && lines.back().facts[1] == nullptr) {
            lines.back().facts[1] = fact;
        } else {
            lines.push_back({false, {fact, nullptr}});
        }
    }

    Area strip = tiles.empty() ? Area{} : body.cut_top(64.0f);
    const float wide =
        (strip.w - theme::kGap * static_cast<float>(kTiles - 1)) / static_cast<float>(kTiles);

    if (!tiles.empty()) {
        body.cut_top(theme::kGap);
    }

    for (const openrac_front_fact* fact : tiles) {
        Area tile = draw_text_box(ui, strip.cut_left(wide));
        strip.cut_left(theme::kGap);
        const Area label = tile.cut_bottom(18.0f);
        paint.text(tile, fact->value, {Font::WIDE, 27.0f}, theme::kBright, Align::CENTRE);
        paint.text(label, fact->label, kSmallText, theme::kMuted, Align::CENTRE);
    }

    const Area box = draw_box(ui, body);
    ListSpec spec;
    spec.name = "facts";
    spec.count = static_cast<int>(lines.size());
    spec.heading = [&lines](int n) {
        return lines[static_cast<std::size_t>(n)].heading;
    };
    spec.empty = say("Nothing more yet");
    ui.list(box, spec, [&](const ListRow& row) {
        const Line& line = lines[static_cast<std::size_t>(row.index)];
        const Area inner = row.area.inset(theme::kPad * 0.5f, 0.0f);

        if (line.heading) {
            paint.text(inner, line.facts[0]->label, kHeadingText, theme::kGold);
            paint.rule(row.area);
            return;
        }

        // Two figures a row.
        constexpr float kBetween = 28.0f;
        const float half = (inner.w - kBetween) * 0.5f;
        paint.rule(row.area);

        for (std::size_t n = 0; n < 2; ++n) {
            if (line.facts[n] == nullptr) {
                continue;
            }

            Area cell{inner.x + static_cast<float>(n) * (half + kBetween), inner.y, half, inner.h};
            const char* const value = line.facts[n]->value;
            const float digits = second_width(
                paint.width(line.facts[n]->label, kBodyText) + theme::kPad,
                paint.width(value, kBodyText) + 1.0f,
                cell.w
            );
            paint.text(cell.cut_right(digits), value, kBodyText, theme::kBright, Align::RIGHT);
            cell.cut_right(theme::kPad);
            paint.text(
                cell,
                line.facts[n]->label,
                kBodyText,
                row.item.focused ? theme::kBright : theme::kGold
            );
        }
    });
}

// The ranking. The three best carry their cup.
void draw_ranking(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const openrac_front_board* board = state.board_count > 0 ? state.boards + state.board : nullptr;
    const bool clans = board != nullptr && board->clans != 0;
    Area table = draw_box(ui, body);

    // Which ranking, where the server keeps more than one.
    if (state.board_count > 1) {
        const Area choice = table.cut_top(theme::kRow + 2.0f);
        const int step = ui.option(choice, say("RANKED BY"), board->name);

        if (step != 0) {
            const int next =
                (state.board + (step < 0 ? state.board_count - 1 : 1)) % state.board_count;
            front.send(OPENRAC_FRONT_DO_RANKS, state.boards[next].id, 1);
            ui.list_select("ranks", 0);
        }

        table.cut_top(4.0f);
    }

    Area head = Area{table.x, table.y, table.w, theme::kRow}.inset(theme::kPad * 0.5f, 0.0f);
    const Area rows = draw_heading(ui, table, "");
    constexpr float kPlace = 46.0f;
    constexpr float kScore = 92.0f;
    // A clan's row has no wins of its own to tell, and no clan beside it.
    const float record = front.wide() && !clans ? 120.0f : 0.0f;
    const float clan = front.wide() && !clans ? 150.0f : 0.0f;
    head.cut_left(kPlace);
    head.cut_right(Ui::bar_width(rows, state.rank_count));
    paint.text(head.cut_right(kScore), say("SCORE"), kHeadingText, theme::kGold, Align::RIGHT);

    if (record > 0.0f) {
        paint.text(head.cut_right(record), say("RECORD"), kHeadingText, theme::kGold, Align::RIGHT);
        head.cut_right(20.0f);
        paint.text(head.cut_right(clan), say("CLAN"), kHeadingText, theme::kGold);
    }

    paint.text(head, clans ? say("CLAN") : say("PLAYER"), kHeadingText, theme::kGold);

    ListSpec spec;
    spec.name = "ranks";
    spec.count = state.rank_count;
    spec.key = [&state](int n) {
        return state.ranks[n].key;
    };
    spec.empty =
        state.searching != 0 ? say("Looking...") : say("No ranked game has been played yet");
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        const openrac_front_rank& rank = state.ranks[row.index];
        constexpr Colour kCups[3] =
            {{255, 214, 92, 1.0f}, {214, 220, 228, 1.0f}, {214, 142, 84, 1.0f}};
        Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);

        Area place = line.cut_left(kPlace);

        if (rank.place >= 1 && rank.place <= 3) {
            paint.icon(Icon::TROPHY, place.cut_left(16.0f), 14.0f, kCups[rank.place - 1]);
            place.cut_left(4.0f);
        }

        const Colour tone = row.item.focused ? theme::kBright : theme::kGold;
        paint.text(place, std::to_string(rank.place), kBodyText, tone);
        paint.text(line.cut_right(kScore), rank.score, kBodyText, theme::kBright, Align::RIGHT);

        if (record > 0.0f) {
            paint.text(line.cut_right(record), rank.record, kBodyText, theme::kMuted, Align::RIGHT);
            line.cut_right(20.0f);
            paint.text(line.cut_right(clan), rank.clan, kBodyText, theme::kMuted);
        }

        paint.text(line, rank.name, kBodyText, name_colour(rank.flags, row.item.focused));
    });

    // A long ranking is fetched as the player reaches its end.
    if (result.cursor >= 0 && result.cursor + 8 >= state.rank_count && state.searching == 0
        && state.rank_count < state.ladder_size) {
        front.send(OPENRAC_FRONT_DO_RANKS, board != nullptr ? board->id : 0, state.rank_count + 1);
    }
    if (result.chosen >= 0) {
        if (const openrac_front_person* person =
                front.find_person(state.ranks[result.chosen].key)) {
            front.show_person(*person);
        }
    }
}

}  // namespace

void draw_stats(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();
    const Area top = cut_tabs(ui, body);
    std::vector<std::string_view> tabs(state.fact_pages, state.fact_pages + state.fact_page_count);
    tabs.push_back(say("RANKING"));
    memory.stat_tab =
        std::min(ui.tabs(top, tabs, memory.stat_tab), static_cast<int>(tabs.size()) - 1);

    if (memory.stat_tab == static_cast<int>(tabs.size()) - 1) {
        draw_ranking(front, body);
    } else {
        draw_record(front, body, memory.stat_tab);
    }

    ui.hints({{PRESS_BACK, say("BACK")}});
}

void draw_settings(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();
    const Area top = cut_tabs(ui, body);
    const std::vector<std::string_view> tabs(
        state.setting_pages, state.setting_pages + state.setting_page_count
    );
    memory.setting_tab = ui.tabs(top, tabs, memory.setting_tab);
    const Area help = draw_text_box(ui, body.cut_bottom(46.0f));
    body.cut_bottom(theme::kGap);
    const OptionsResult result = draw_options(
        front,
        draw_box(ui, body),
        tabs.empty() ? std::string_view("settings")
                     : tabs[static_cast<std::size_t>(memory.setting_tab)],
        state.settings,
        state.setting_count,
        memory.setting_tab,
        {},
        OPENRAC_FRONT_DO_SETTING,
        OPENRAC_FRONT_DO_SETTING_TEXT
    );

    if (result.selected != nullptr) {
        front.paint().wrapped(help, result.selected->help, kBodyText, theme::kGold, 17.0f);
    }

    ui.hints({{PRESS_ACCEPT, say("CHANGE")}, {PRESS_BACK, say("BACK")}});
}

}  // namespace openrac::mpui::front
