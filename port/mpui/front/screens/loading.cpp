// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LOADING: a match's map on its way. The map, what one has to do there, the rules, the weapons and
// who plays, each in a box of its own. There is nothing to choose, so no input is read.
#include <algorithm>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The weapons stand in two columns.
constexpr int kWeaponColumns = 2;

// The rules, line by line: a name with its value at the right, or a line by itself.
void draw_terms(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    Painter& paint = front.paint();
    Area box = draw_heading(front.ui(), draw_box(front.ui(), area), say("RULES"));

    for (int n = 0; n < state.term_count && box.h >= theme::kRow; ++n) {
        const openrac_front_fact& term = state.terms[n];
        const Area row = box.cut_top(theme::kRow);
        Area line = row.inset(theme::kPad * 0.5f, 0.0f);
        paint.rule(row);

        if (term.value[0] == 0) {
            paint.text(line, term.label, kBodyText, theme::kGold);
            continue;
        }

        const float wide = std::min(paint.width(term.value, kBodyText) + 1.0f, line.w * 0.68f);
        paint.text(line.cut_right(wide), term.value, kBodyText, theme::kBright, Align::RIGHT);
        line.cut_right(6.0f);
        paint.text(line, term.label, kBodyText, theme::kGold);
    }
}

// The weapons of the match, the ones it goes without dark.
void draw_weapons(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    Painter& paint = front.paint();
    const Area box = draw_heading(front.ui(), draw_box(front.ui(), area), say("WEAPONS"));
    const int rows = (state.weapon_count + kWeaponColumns - 1) / kWeaponColumns;

    if (rows == 0) {
        return;
    }

    const float wide = box.w / static_cast<float>(kWeaponColumns);
    const float high = box.h / static_cast<float>(rows);
    const float side = std::min(wide, high) * 0.82f;

    for (int n = 0; n < state.weapon_count; ++n) {
        const Area cell{
            box.x + static_cast<float>(n / rows) * wide,
            box.y + static_cast<float>(n % rows) * high,
            wide,
            high
        };
        const bool on = (state.weapons_on >> n & 1) != 0;
        paint.picture(
            {state.weapon_pictures[n], 0.0f, 0.0f, 1.0f, 1.0f, true},
            {cell.middle_x() - side * 0.5f, cell.middle_y() - side * 0.5f, side, side},
            on ? theme::kGold : theme::kMuted.faded(0.35f)
        );
    }
}

// Who plays, by team.
void draw_players(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    Painter& paint = front.paint();
    Area box = draw_heading(front.ui(), draw_box(front.ui(), area), say("PLAYERS"));
    const float high =
        std::min(theme::kRow, box.h / static_cast<float>(std::max(state.people_count, 1)));

    for (int n = 0; n < state.people_count; ++n) {
        const openrac_front_person& person = state.people[n];
        Area line = box.cut_top(high).inset(theme::kPad * 0.5f, 0.0f);
        const Area team = line.cut_left(14.0f);
        line.cut_left(5.0f);

        if (state.match.team_play != 0) {
            draw_team(front, {team.middle_x(), team.middle_y()}, person.team, 9.0f);
        } else {
            Colour colour;
            const Icon mark = person_mark(person, colour);
            paint.icon(mark, team, 12.0f, colour);
        }

        draw_name(front, line, person, name_colour(person.flags, false));
    }
}

}  // namespace

void draw_loading(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const bool wide = front.wide();
    const bool plan = wide && state.map_plan != 0;

    // ---- The map and what one does there ----

    Area top = body.cut_top(wide ? 134.0f : 112.0f);
    body.cut_top(theme::kGap);
    const Area picture = top.cut_left(wide ? 330.0f : 220.0f);
    top.cut_left(theme::kGap);
    draw_map_photo(front, picture, state.match.map_name, state.match.mode_name);
    const Area goal = draw_heading(ui, draw_box(ui, top), say("GOAL"));
    paint.wrapped(
        Area{goal.x, goal.y + 6.0f, goal.w, goal.h - 6.0f}.inset(theme::kPad * 0.5f, 0.0f),
        state.goal,
        kBodyText,
        theme::kGold,
        18.0f
    );

    // ---- The rest, side by side ----

    if (plan) {
        draw_framed_picture(front, body.cut_left(body.h), state.map_plan);
        body.cut_left(theme::kGap);
    }

    const Area players = body.cut_right(wide ? 168.0f : 156.0f);
    body.cut_right(theme::kGap);
    const Area weapons = body.cut_right(wide ? 116.0f : 124.0f);
    body.cut_right(theme::kGap);
    draw_terms(front, body);
    draw_weapons(front, weapons);
    draw_players(front, players);
}

}  // namespace openrac::mpui::front
