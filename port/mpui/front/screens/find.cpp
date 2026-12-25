// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// FIND GAME: the open games by mode, the player's own filters, and the selected game's map, rules
// and players before joining.

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The tabs of modes, "ALL" first; the numbers are the game's.
constexpr std::array<const char*, 4> kTabs{"games|ALL", "SIEGE", "CTF", "DEATHMATCH"};

// The list's columns at the right of the game's name.
constexpr float kPing = 48.0f;
constexpr float kPlayers = 44.0f;
constexpr float kMark = 16.0f;
constexpr int kMarks = 4;
constexpr float kMap = 104.0f;

void draw_row(Front& front, const ListRow& row, const openrac_front_game& game) {
    Painter& paint = front.paint();
    const bool closed = (game.flags & (OPENRAC_FRONT_GAME_FULL | OPENRAC_FRONT_GAME_REFUSED)) != 0;
    const Colour tone = closed             ? theme::kDisabled
                        : row.item.focused ? theme::kBright
                                           : theme::kGold;
    const Colour quiet = row.item.focused ? theme::kBright : theme::kMuted;
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
    front.ui().ping(line.cut_right(kPing), game.ping);
    paint.text(
        line.cut_right(kPlayers), of_text(game.players, game.most), kBodyText, tone, Align::RIGHT
    );
    line.cut_right(6.0f);

    // The marks a player looks for before choosing, side by side from the right.
    Area marks = line.cut_right(kMark * kMarks);
    const auto mark = [&](std::uint32_t flag, Icon icon, Colour colour) {
        if ((game.flags & flag) != 0) {
            paint.icon(icon, marks.cut_right(kMark), 12.0f, colour);
        }
    };
    mark(OPENRAC_FRONT_GAME_LOCKED, Icon::LOCK, tone);
    mark(OPENRAC_FRONT_GAME_TRUSTED, Icon::SHIELD, tone);
    mark(OPENRAC_FRONT_GAME_VOICE, Icon::MICROPHONE, tone);
    mark(OPENRAC_FRONT_GAME_FRIENDS, Icon::FRIEND, theme::kFriend);

    // The narrow picture leaves the map to the game's own card.
    if (front.wide()) {
        paint.text(line.cut_right(kMap), game.map_name, kBodyText, quiet);
    }

    line.cut_right(5.0f);
    paint.text(line, game.name, kBodyText, tone);
}

// The selected game: its map, what is played, by which rules and by whom.
void draw_detail(Front& front, Area area, const openrac_front_game* game) {
    const openrac_front_state& state = front.state();
    Painter& paint = front.paint();

    if (game == nullptr) {
        const Area box = draw_text_box(front.ui(), area);
        paint.icon(
            Icon::SEARCH,
            {box.x, box.y + box.h * 0.3f, box.w, 30.0f},
            28.0f,
            theme::kMuted.faded(0.6f)
        );
        paint.wrapped(
            {box.x, box.y + box.h * 0.3f + 38.0f, box.w, 60.0f},
            say("Select a game to see its map, its rules and who is in it"),
            kSmallText,
            theme::kMuted,
            16.0f,
            Align::CENTRE
        );
        return;
    }

    Area picture = area.cut_top(std::min(area.w * 0.5f, 108.0f));
    area.cut_top(theme::kGap);
    draw_framed_picture(front, picture, state.map_picture);
    Area box = draw_text_box(front.ui(), area);
    Area title = box.cut_top(theme::kRow);

    if ((game->flags & OPENRAC_FRONT_GAME_LOCKED) != 0) {
        paint.icon(Icon::LOCK, title.cut_right(14.0f), 13.0f, theme::kGold);
    }

    paint.text(title, game->name, kNameText, theme::kBright);

    // Why the game cannot be joined comes before who is in it.
    const char* reason = game->reason[0] != 0                           ? game->reason
                         : (game->flags & OPENRAC_FRONT_GAME_FULL) != 0 ? say("This game is full")
                         : (game->flags & OPENRAC_FRONT_GAME_STARTED) != 0
                             ? say("The match has started")
                             : nullptr;

    // Long names and rules leave the lines under them their room.
    const auto lines = reason == nullptr ? std::size_t{1}
                                         : 1 + paint.wrap(reason, kSmallText, box.w - 18.0f).size();
    const Area foot =
        box.cut_bottom(static_cast<float>(std::min<std::size_t>(lines, 3)) * 15.0f + 8.0f);
    draw_pair(front, box, game->map_name, game->mode_name, kBodyText, theme::kGold, 17.0f);
    draw_pair(
        front, box, minutes_text(game->minutes), game->rules, kSmallText, theme::kMuted, 15.0f
    );
    box.h = foot.bottom() - box.y;
    paint.text(box.cut_top(15.0f), say("Host: {0}", game->host), kSmallText, theme::kMuted);

    if (reason != nullptr) {
        const Area sign = box.cut_left(15.0f);
        paint.icon(Icon::WARNING, {sign.x, sign.y, sign.w, 18.0f}, 12.0f, theme::kDanger);
        box.cut_left(3.0f);
        box.cut_top(1.5f);
        box.cut_top(
            paint.wrapped({box.x, box.y, box.w, 30.0f}, reason, kSmallText, theme::kDanger, 15.0f)
        );
        box = {sign.x, box.y, box.right() - sign.x, box.h};
    }

    // Nothing to part from the names when none has room.
    if (game->seated <= 0 || box.h < 20.0f) {
        return;
    }

    box.cut_top(3.0f);
    paint.fill({box.x, box.y - theme::kRule * 0.5f, box.w, theme::kRule}, theme::kLine);
    box.cut_top(3.0f);

    // Two columns of names.
    const float half = box.w * 0.5f;

    for (int n = 0; n < game->seated && n < 8; ++n) {
        const Area cell{
            box.x + (n % 2 != 0 ? half : 0.0f),
            box.y + static_cast<float>(n / 2) * 17.0f,
            half - 4.0f,
            17.0f
        };

        if (cell.bottom() <= box.bottom() + 2.0f) {
            paint.text(cell, game->people[n], kSmallText, theme::kGold);
        }
    }
}

}  // namespace

void draw_find(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();

    Area top = cut_tabs(ui, body);
    std::vector<int> shown;

    for (int n = 0; n < state.game_count; ++n) {
        if (memory.game_mode < 0 || state.games[n].mode == memory.game_mode) {
            shown.push_back(n);
        }
    }

    const int count = static_cast<int>(shown.size());
    const int hidden = state.filtered;

    if (front.wide()) {
        const std::string text =
            say_count(count, "{0} game", "{0} games")
            + (hidden > 0 ? ", " + say_count(hidden, "one|{0} hidden", "many|{0} hidden")
                          : std::string());
        draw_count(front, top, text);
    }

    // The game numbers Siege 0, Capture the Flag 1 and Deathmatch 2.
    std::array<std::string_view, kTabs.size()> labels;
    std::ranges::transform(kTabs, labels.begin(), [](const char* tab) { return say(tab); });
    memory.game_mode = ui.tabs(top, labels, memory.game_mode + 1) - 1;

    const Area detail = body.cut_right(front.wide() ? 252.0f : 172.0f);
    body.cut_right(theme::kGap);
    const Area table = draw_box(ui, body);
    const Area rows = draw_heading(ui, table, say("GAME"), {}, Align::LEFT);
    constexpr TextStyle kColumn{Font::WIDE, 13.0f};
    Area head = Area{table.x, table.y, table.w, theme::kRow}.inset(theme::kPad * 0.5f, 0.0f);
    head.cut_right(Ui::bar_width(rows, count));
    front.paint().text(head.cut_right(kPing), say("PING"), kColumn, theme::kGold, Align::RIGHT);
    head.cut_right(kPlayers + 6.0f + kMark * kMarks);

    if (front.wide()) {
        front.paint().text(head.cut_right(kMap), say("MAP"), kColumn, theme::kGold);
    }

    ListSpec spec;
    spec.name = "games";
    spec.count = count;
    spec.key = [&](int n) {
        return state.games[shown[static_cast<std::size_t>(n)]].key;
    };
    spec.empty = state.searching != 0   ? say("Looking for games...")
                 : state.game_count > 0 ? say("No game in this mode")
                 : hidden > 0           ? say("Your filters hide every game")
                                        : say("No game is open. Create the first!");

    // A game chosen on another screen is the one selected here.
    if (memory.game != 0) {
        for (int n = 0; n < count; ++n) {
            if (spec.key(n) == memory.game) {
                ui.list_select(spec.name, n);
            }
        }

        memory.game = 0;
    }

    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        draw_row(front, row, state.games[shown[static_cast<std::size_t>(row.index)]]);
    });
    const openrac_front_game* selected =
        result.cursor >= 0 ? &state.games[shown[static_cast<std::size_t>(result.cursor)]] : nullptr;
    const std::uint64_t key = selected != nullptr ? selected->key : 0;

    // The game fetches the picture and the players of the one selected.
    if (key != memory.shown_map) {
        memory.shown_map = key;
        front.send(OPENRAC_FRONT_DO_SHOW_MAP, 0, 0, key);
    }

    draw_detail(front, detail, selected);

    if (result.chosen >= 0) {
        if ((selected->flags & OPENRAC_FRONT_GAME_LOCKED) != 0
            && (selected->flags & OPENRAC_FRONT_GAME_INVITED) == 0) {
            openrac_front_command join{};
            join.kind = OPENRAC_FRONT_DO_JOIN_GAME;
            join.key = key;
            front.ask(say("PASSWORD"), say("{0} asks for a password.", selected->name), join, true);
        } else {
            front.send(OPENRAC_FRONT_DO_JOIN_GAME, 0, 0, key);
        }
    }
    if (ui.take(PRESS_SQUARE)) {
        ui.sound(SOUND_SELECT);
        front.show(Popup::FILTERS);
    }
    if (ui.take(PRESS_CIRCLE)) {
        ui.sound(SOUND_SELECT);
        front.send(OPENRAC_FRONT_DO_REFRESH, OPENRAC_FRONT_FIND);
    }

    ui.hints(
        {{PRESS_ACCEPT, say("JOIN"), selected != nullptr},
         {PRESS_SQUARE, state.filters_on != 0 ? say("FILTERS ON") : say("FILTERS")},
         {PRESS_CIRCLE, say("REFRESH")},
         {PRESS_BACK, say("BACK")}}
    );
}

void draw_filters_popup(Front& front) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    const Area area =
        begin_popup(front, "filters", 420.0f, 12.0f * theme::kRow + 52.0f, say("FILTERS"));
    const std::array<const char*, 1> commands{say("RESET FILTERS")};
    const OptionsResult result = draw_options(
        front,
        area,
        "filter rows",
        state.filters,
        state.filter_count,
        0,
        commands,
        OPENRAC_FRONT_DO_FILTER,
        OPENRAC_FRONT_DO_NOTHING
    );

    if (result.command == 0) {
        front.send(OPENRAC_FRONT_DO_FILTER);
    }

    ui.hints({{PRESS_ACCEPT, say("CHANGE")}, {PRESS_BACK, say("DONE")}});

    if (ui.take(PRESS_BACK) || ui.take(PRESS_SQUARE)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    }

    ui.end_layer();
}

}  // namespace openrac::mpui::front
