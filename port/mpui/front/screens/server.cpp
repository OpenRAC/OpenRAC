// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A page the server describes: its texts, its controls and its tables, one under the other in a
// list that scrolls, with what the selected one is about at the side.

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

constexpr float kSideWide = 236.0f;    // The box at the side of a wide picture.
constexpr float kSideNarrow = 48.0f;   // The same under the list on a narrow one.
constexpr float kListMargin = 24.0f;   // What the list keeps for its scroll bar and its edges.
constexpr std::uint64_t kLines = 256;  // More rows than one item can have.

const TextStyle& text_style(TextLook look) {
    return look == TextLook::HEADING ? kHeadingText
           : look == TextLook::SMALL ? kSmallText
                                     : kBodyText;
}

Align text_align(TextAlign align) {
    return align == TextAlign::CENTRE  ? Align::CENTRE
           : align == TextAlign::RIGHT ? Align::RIGHT
                                       : Align::LEFT;
}

// Splits the page into rows `width` units wide.
std::vector<PageRow> lay_out(const Painter& paint, const ScreenSpec& page, float width) {
    std::vector<PageRow> rows;

    for (const PageItem& item : page.items) {
        if (item.kind == ItemKind::TEXT) {
            auto lines = paint.wrap(item.label, text_style(item.look), width);

            // An empty text keeps its line, to part what stands above and under it.
            if (lines.empty()) {
                lines.emplace_back();
            }
            for (int n = 0; std::string& line : lines) {
                rows.push_back({&item, n++, std::move(line)});
            }
        } else if (item.kind == ItemKind::TABLE) {
            const bool named =
                std::any_of(item.columns.begin(), item.columns.end(), [](const Column& column) {
                    return !column.label.empty();
                });

            for (int n = named ? -1 : 0; n < std::ssize(item.rows); ++n) {
                rows.push_back({&item, n, {}});
            }
        } else {
            rows.push_back({&item, 0, {}});
        }
    }

    return rows;
}

// Whether the row is only there to be read.
bool is_reading(const PageRow& row) {
    return row.item->kind == ItemKind::TEXT
           || (row.item->kind == ItemKind::TABLE
               && (row.line < 0 || row.item->action.kind == ActionKind::NONE));
}

void draw_text_row(Front& front, const ListRow& row, const PageRow& it) {
    const PageItem& item = *it.item;
    Colour tone = item.look == TextLook::SMALL ? theme::kMuted : theme::kGold;

    if (item.colour) {
        tone =
            {static_cast<std::uint8_t>(*item.colour >> 16),
             static_cast<std::uint8_t>(*item.colour >> 8),
             static_cast<std::uint8_t>(*item.colour)};
    } else if (row.item.focused) {
        tone = theme::kBright;
    }

    front.paint().text(
        row.area.inset(theme::kPad * 0.5f, 0.0f),
        it.text,
        text_style(item.look),
        tone,
        text_align(item.align)
    );

    if (item.look == TextLook::HEADING) {
        front.paint().rule(row.area);
    }
}

void draw_table_row(Front& front, const ListRow& row, const PageRow& it) {
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
    const float whole = line.w;

    for (std::size_t n = 0; n < it.item->columns.size(); ++n) {
        const Column& column = it.item->columns[n];
        const float wide = whole * static_cast<float>(column.width) * 0.01f;
        Area cell = line.cut_left(wide);
        // The columns keep apart, but for what stands against the right edge.
        cell.w -= n + 1 < it.item->columns.size() ? 6.0f : 0.0f;
        front.paint().text(
            cell,
            it.line < 0 ? column.label : it.item->rows[static_cast<std::size_t>(it.line)][n],
            it.line < 0 ? kSmallText : kBodyText,
            it.line < 0        ? theme::kMuted
            : row.item.focused ? theme::kBright
                               : theme::kGold,
            text_align(column.align)
        );
    }

    front.paint().rule(row.area);
}

// Returns the command that tells the server that `item` now has `value`.
openrac_front_command make_command(const ScreenSpec& page, const PageItem& item, int value) {
    openrac_front_command command{};
    command.kind = OPENRAC_FRONT_DO_SERVER;
    command.value = value;
    copy_text(command.name, sizeof command.name, item.action.target);

    // A button and a table's row keep no value.
    if (!item.key.empty()) {
        command.key = ServerPages::value_key(page, item);
    }

    return command;
}

// Draws a control and answers it.
void draw_control(Front& front, const ScreenSpec& page, const ListRow& row, const PageItem& item) {
    Ui& ui = front.ui();
    const ServerPages::Value now = front.pages().value(page, item);

    switch (item.kind) {
        case ItemKind::CHOICE: {
            const int count = static_cast<int>(item.choices.size());
            const int at = now.number;
            const int moved = ui.option(
                row.item, row.area, item.label, item.choices[static_cast<std::size_t>(at)]
            );

            if (moved != 0) {
                const int next = (at + (moved < 0 ? count - 1 : 1)) % count;
                front.pages().send(make_command(page, item, next), true);
            }
            break;
        }
        case ItemKind::TOGGLE: {
            bool on = now.number != 0;

            if (ui.toggle(row.item, row.area, item.label, on)) {
                front.pages().send(make_command(page, item, on ? 1 : 0), true);
            }
            break;
        }
        case ItemKind::NUMBER: {
            const auto range = static_cast<float>(item.high - item.low);
            const auto step = static_cast<float>(item.step);
            float share = static_cast<float>(now.number - item.low) / range;

            if (ui.slider(
                    row.item, row.area, item.label, share, step / range, std::to_string(now.number)
                )) {
                const int steps = static_cast<int>(std::lround(share * range / step));
                const int next = std::clamp(item.low + steps * item.step, item.low, item.high);

                if (next != now.number) {
                    front.pages().send(make_command(page, item, next), true);
                }
            }
            break;
        }
        case ItemKind::INPUT: {
            const std::string_view value =
                now.text.empty() ? std::string_view(say("None")) : std::string_view(now.text);
            const float wants = front.paint().width(value, kBodyText) + 1.0f;
            const Area line = ui.option_row(row.area, item.label, row.item, wants);
            front.paint().text(
                line,
                value,
                kBodyText,
                now.text.empty()   ? theme::kMuted
                : row.item.focused ? theme::kBright
                                   : theme::kGold,
                Align::RIGHT
            );

            if (row.item.chosen) {
                front.ask(
                    item.label,
                    (item.help.empty() ? std::string() : item.help + "\n")
                        + say(
                            "This goes to the server. Never type a password or your recovery "
                            "words here."
                        ),
                    make_command(page, item, 0),
                    false,
                    item.most,
                    now.text
                );
            }
            break;
        }
        default:
            front.paint().text(
                row.area,
                item.label,
                kHeadingText,
                row.item.focused ? theme::kBright : theme::kGold,
                Align::CENTRE
            );
            front.paint().rule(row.area);
            break;
    }
}

}  // namespace

void draw_server_page(Front& front, Area body, int index) {
    const ScreenSpec& page = *front.pages().page(index);
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const bool helps = std::any_of(page.items.begin(), page.items.end(), [](const PageItem& item) {
        return !item.help.empty();
    });
    Area side;

    if (helps && front.wide()) {
        side = body.cut_right(kSideWide);
        body.cut_right(theme::kGap);
    } else if (helps) {
        side = body.cut_bottom(kSideNarrow);
        body.cut_bottom(theme::kGap);
    }

    const Area area = draw_box(ui, body);
    ServerPages::Layout& layout = front.pages().layout;

    if (layout.page != index || layout.width != area.w) {
        layout = {index, area.w, lay_out(paint, page, area.w - kListMargin)};
    }

    const std::vector<PageRow>& rows = layout.rows;
    const auto row_at = [&rows](int n) -> const PageRow& {
        return rows[static_cast<std::size_t>(n)];
    };
    // On a page longer than the picture the selection also stops on what is only read, so the
    // arrows reach all of it.
    const bool scrolls = static_cast<float>(rows.size()) * theme::kRow > area.h;
    const std::string name = "server page " + page.id;
    ListSpec spec;
    spec.name = name;
    spec.count = static_cast<int>(rows.size());
    spec.lines = false;
    spec.key = [&](int n) {
        const PageRow& row = row_at(n);
        return static_cast<std::uint64_t>(row.item - page.items.data()) * kLines
               + static_cast<std::uint64_t>(row.line + 2);
    };
    spec.heading = [&, scrolls](int n) {
        return !scrolls && is_reading(row_at(n));
    };
    const PageItem* selected = nullptr;
    Action action;
    int chosen = 0;

    const ListResult result = ui.list(area, spec, [&](const ListRow& row) {
        const PageRow& it = row_at(row.index);

        if (row.item.focused) {
            selected = it.item;
        }
        if (it.item->kind == ItemKind::TEXT) {
            draw_text_row(front, row, it);
        } else if (it.item->kind == ItemKind::TABLE) {
            draw_table_row(front, row, it);
        } else {
            draw_control(front, page, row, *it.item);
        }
    });

    // Taken after the list is drawn: an action may leave this page.
    if (result.chosen >= 0) {
        const PageRow& it = row_at(result.chosen);

        if (it.item->kind == ItemKind::BUTTON
            || (it.item->kind == ItemKind::TABLE && !is_reading(it))) {
            action = it.item->action;
            chosen = it.item->kind == ItemKind::TABLE ? it.line : 0;
        }
    }
    if (helps) {
        const std::string_view help =
            selected != nullptr && !selected->help.empty() ? selected->help : page.help;
        paint.wrapped(
            draw_text_box(ui, side), help, kBodyText, theme::kGold, front.wide() ? 18.0f : 17.0f
        );
    }

    ui.hints({{PRESS_ACCEPT, say("SELECT")}, {PRESS_BACK, say("BACK")}});
    front.run(action, chosen);
}

}  // namespace openrac::mpui::front
