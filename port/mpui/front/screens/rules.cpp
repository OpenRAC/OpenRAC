// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A game server's rules and privacy policy: to accept on the way in, or to read again. The server
// writes them, so they may be one word or a page long and are never translated.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

constexpr float kWidth = 560.0f;
constexpr float kPitch = 17.0f;
constexpr float kHead = 28.0f;
constexpr float kButtons = 38.0f;
// A press meant for the screen before does not accept rules that appeared meanwhile.
constexpr double kSettleSeconds = 0.6;

// One line of the box.
struct Line {
    std::string text;
    TextStyle style = kBodyText;
    Colour colour = theme::kGold;
};

// Adds `text` to `lines`, wrapped to `width`.
void add(
    std::vector<Line>& lines, Painter& paint, std::string_view text, float width, const Line& look
) {
    for (std::string& each : paint.wrap(text, look.style, width)) {
        lines.push_back({std::move(each), look.style, look.colour});
    }
}

// Returns where the point `number` ("2. " or "2) ") of a list starts in `text` at or after `from`,
// npos for nowhere.
std::size_t find_point(std::string_view text, int number, std::size_t from) {
    const std::string digits = std::to_string(number);

    for (std::size_t at = text.find(digits, from); at != std::string_view::npos;
         at = text.find(digits, at + 1)) {
        const std::size_t end = at + digits.size();

        // After the end of a sentence: "at most 2. " is no point.
        const bool starts =
            at == 0
            || (at > 1 && text[at - 1] == ' '
                && std::string_view(".!?;:)").find(text[at - 2]) != std::string_view::npos);

        if (starts && end + 1 < text.size() && (text[end] == '.' || text[end] == ')')
            && text[end + 1] == ' ') {
            return at;
        }
    }

    return std::string_view::npos;
}

// Splits a server's text, which is one line, into the points it counts: "1. ... 2. ...".
std::vector<std::string_view> split_points(std::string_view text) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    std::size_t next = find_point(text, 1, 0);

    // One number alone is no list.
    if (next == std::string_view::npos || find_point(text, 2, next) == std::string_view::npos) {
        return {text};
    }

    for (int number = 1; next != std::string_view::npos; next = find_point(text, ++number, next)) {
        if (next > start) {
            parts.push_back(text.substr(start, next - start));
        }

        start = next;
    }

    parts.push_back(text.substr(start));

    return parts;
}

// Adds one of the server's two texts under its heading.
void add_text(
    std::vector<Line>& lines, Painter& paint, const char* heading, const char* text, float width
) {
    if (text == nullptr || text[0] == 0) {
        return;
    }

    if (!lines.empty()) {
        lines.emplace_back();
    }

    lines.push_back({heading, kHeadingText, theme::kGold});

    for (const std::string_view part : split_points(text)) {
        add(lines, paint, part, width, {{}, kBodyText, theme::kBright});
    }
}

// Returns everything the box has to read.
std::vector<Line> read_lines(Front& front, float width) {
    const openrac_front_rules& rules = front.state().rules;
    Painter& paint = front.paint();
    std::vector<Line> lines;

    if (rules.state == OPENRAC_FRONT_RULES_LOADING) {
        add(lines, paint, say("Reading the server's rules..."), width, {});
        return lines;
    }

    if (rules.state == OPENRAC_FRONT_RULES_FAILED) {
        add(lines, paint, say("The server did not show its rules. Try again later."), width, {});
        return lines;
    }

    if (rules.changed != 0) {
        add(lines,
            paint,
            say("The rules changed since you accepted them."),
            width,
            {{}, kBodyText, theme::kWarning});
    }

    if (rules.official == 0) {
        add(lines,
            paint,
            say("OpenRAC does not run this server. Join only if you trust its owner."),
            width,
            {{}, kSmallText, theme::kMuted});
    }

    add_text(lines, paint, say("RULES"), rules.rules, width);
    add_text(lines, paint, say("PRIVACY"), rules.privacy, width);

    return lines;
}

// Draws the server's name and, for one that is not OpenRAC's own, its address.
void draw_server(Front& front, Area line) {
    const openrac_front_rules& rules = front.state().rules;
    Painter& paint = front.paint();

    if (rules.locked != 0) {
        paint.icon(Icon::LOCK, line.cut_right(18.0f), 12.0f, theme::kMuted);
    }

    if (rules.official == 0 && std::string_view(rules.address) != rules.server) {
        const float wide = std::min(paint.width(rules.address, kSmallText) + 1.0f, line.w * 0.5f);

        paint.text(line.cut_right(wide), rules.address, kSmallText, theme::kMuted, Align::RIGHT);
        line.cut_right(12.0f);
    }

    paint.text(line, rules.server, kNameText, theme::kBright);
}

}  // namespace

int draw_rules_popup(Front& front) {
    const openrac_front_rules& rules = front.state().rules;
    Memory& memory = front.memory();
    Ui& ui = front.ui();
    const float inside = message_width(std::min(kWidth, front.paint().picture().w - 60.0f));
    const std::vector<Line> lines = read_lines(front, Ui::reading_width(inside));
    const bool loading = rules.state == OPENRAC_FRONT_RULES_LOADING;
    const bool failed = rules.state == OPENRAC_FRONT_RULES_FAILED;
    const float high = static_cast<float>(lines.size()) * kPitch + (loading ? 14.0f : 0.0f);

    Area area = begin_message(front, "rules", kWidth, kHead + high + kButtons, say("SERVER RULES"));

    // The yes is the first choice: a player who is here wants to play here.
    const char* yes = failed ? say("RETRY") : say("ACCEPT");
    const char* no = rules.review != 0 ? say("CLOSE") : say("CANCEL");
    const bool asks = failed || (!loading && rules.review == 0);

    if (memory.rules != rules.id || memory.rules_state != rules.state) {
        memory.rules = rules.id;
        memory.rules_state = rules.state;
        memory.rules_since = ui.time();
        ui.stop_editing();
        ui.focus(make_id(asks ? yes : no));
    }

    draw_server(front, area.cut_top(theme::kRow));
    area.cut_top(kHead - theme::kRow);
    const Area row = area.cut_bottom(theme::kAnswer);

    area.cut_bottom(kButtons - theme::kAnswer);

    if (loading) {
        draw_wait(front, area.cut_bottom(8.0f));
    }

    // Whole lines only: half a line at the bottom reads badly.
    if (high > area.h) {
        area.h = std::floor(area.h / kPitch) * kPitch;
    }

    const bool scrolls = ui.reading(
        area,
        "rules text " + std::to_string(rules.id),
        static_cast<int>(lines.size()),
        kPitch,
        [&](int n, const Area& at) {
            const Line& line = lines[static_cast<std::size_t>(n)];
            front.paint().text(at, line.text, line.style, line.colour);
        }
    );

    if (asks && ui.time() - memory.rules_since < kSettleSeconds) {
        ui.take(PRESS_ACCEPT);
    }

    int answer = -1;

    if (asks && ui.button(answer_area(row, 2, 0), yes)) {
        answer = 1;
    }

    if (ui.button(answer_area(row, asks ? 2 : 1, asks ? 1 : 0), no)) {
        answer = 0;
    }

    std::vector<Hint> hints{{PRESS_ACCEPT, say("SELECT")}};

    if (scrolls) {
        hints.push_back({PRESS_R1, say("READ ON")});
    }

    hints.push_back({PRESS_BACK, rules.review != 0 ? say("CLOSE") : say("CANCEL")});
    ui.hints(std::move(hints));

    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        answer = 0;
    }

    ui.end_layer();

    return answer;
}

}  // namespace openrac::mpui::front
