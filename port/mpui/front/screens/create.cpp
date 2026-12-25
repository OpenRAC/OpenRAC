// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// CREATE GAME: the new game's options at the left, page by page, with the map's picture, its plan
// and what the mode is about at the right.

#include <span>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The side of the map's plan, which is square.
constexpr float kPlanSide = 172.0f;

// The map at the right: its picture, its plan, its name and what one does on it.
void draw_map(Front& front, Area area, const openrac_front_option* selected) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const bool plan = front.wide() && state.map_plan != 0;
    const Area picture = area.cut_top(
        plan           ? area.h - kPlanSide - theme::kGap
        : front.wide() ? 122.0f
                       : 104.0f
    );
    area.cut_top(theme::kGap);
    draw_map_photo(front, picture, state.create_map, state.create_mode);

    // The plan fills a frame of its own beside the words' box.
    if (plan) {
        draw_framed_picture(front, area.cut_left(kPlanSide), state.map_plan);
        area.cut_left(theme::kGap);
    }

    Area box = draw_text_box(ui, area);

    // The selected option explains itself; the mode's own words stand above.
    if (state.map_about[0] != 0) {
        const float used = paint.wrapped(box, state.map_about, kBodyText, theme::kGold, 17.0f);
        box.cut_top(used + 8.0f);
    }
    if (selected != nullptr && selected->help[0] != 0 && box.h > 30.0f) {
        if (state.map_about[0] != 0) {
            paint.fill({box.x, box.y - theme::kRule * 0.5f, box.w, theme::kRule}, theme::kLine);
            box.cut_top(6.0f);
        }

        paint.wrapped(box, selected->help, kSmallText, theme::kMuted, 15.0f);
    }
}

}  // namespace

void draw_create(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();
    const int page = std::clamp(memory.create_page, 0, std::max(state.create_page_count - 1, 0));
    const Area left = body.cut_left(front.wide() ? 340.0f : 262.0f);
    body.cut_left(theme::kGap);
    Area box = draw_box(ui, left);

    // A page under the first carries its name; the first offers the others as commands.
    std::span<const char* const> commands;

    if (page == 0) {
        if (state.create_page_count > 1) {
            commands =
                {state.create_pages + 1, static_cast<std::size_t>(state.create_page_count - 1)};
        }
    } else {
        box = draw_heading(ui, box, state.create_pages[page]);
    }

    const OptionsResult result = draw_options(
        front,
        box,
        page == 0 ? "create" : state.create_pages[page],
        state.create,
        state.create_count,
        page,
        commands,
        OPENRAC_FRONT_DO_CREATE_STEP,
        OPENRAC_FRONT_DO_CREATE_TEXT
    );

    if (result.command >= 0) {
        memory.create_page = result.command + 1;
    }

    draw_map(front, body, result.selected);

    if (page != 0 && ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        memory.create_page = 0;
    }
    if (ui.take(PRESS_CIRCLE) || ui.take(PRESS_START)) {
        ui.sound(SOUND_SELECT);
        front.send(OPENRAC_FRONT_DO_CREATE_GAME);
    }

    ui.hints(
        {{PRESS_ACCEPT, say("SELECT")},
         {PRESS_CIRCLE, say("CREATE GAME")},
         {PRESS_BACK, say("BACK")}}
    );
}

}  // namespace openrac::mpui::front
