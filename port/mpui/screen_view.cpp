// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A screen's layout, navigation and drawing: screen_view.h.

#include "mpui/screen_view.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "mpui/badges.h"

namespace openrac::mpui {
namespace {

// The title line is this much taller than a row, as the games set their titles apart.
constexpr float TITLE_LINES = 1.5f;

// The space between a table's columns, in the picture's pixels.
constexpr float COLUMN_GAP = 4.0f;

// Where a choice's value starts, as a share of the screen's width.
constexpr float CHOICE_VALUE_AT = 0.6f;

// A notice's screen id and its one button (the Cross token, as the games' dialogs show it).
constexpr const char* NOTICE_SCREEN = "notice";
constexpr const char* NOTICE_BUTTON = "\x10 OK";

// A modal screen's panel edge, in the picture's pixels, as the games frame their dialog boxes.
constexpr float PANEL_EDGE = 1.0f;

// The scroll bar of a table longer than its page, in the picture's pixels: its width (the columns
// and the cursor's bar end a column gap before it), the arrow at each end (a triangle of
// SCROLL_ARROW_H one-pixel steps, in a space SCROLL_ARROW_SPACE high), and the thumb's inset from
// the track's sides.
constexpr float SCROLL_BAR_W = 7.0f;
constexpr float SCROLL_ARROW_H = 3.0f;
constexpr float SCROLL_ARROW_SPACE = 5.0f;
constexpr float SCROLL_THUMB_INSET = 2.0f;

// The space between a modal screen's panel edge and its items, in the picture's pixels.
constexpr float MODAL_MARGIN = 8.0f;

// What a division of heights may be short of a whole number of lines by.
constexpr float ROUNDING = 0.001f;

// A column's width is a percentage of its table's.
constexpr float PERCENT = 100.0f;

// Returns the longest start of `text` that `skin` draws within `width` in `style`.
std::string_view fit(const Skin& skin, std::string_view text, float width, TextStyle style) {
    // Most cells fit whole; only a long name is cut.
    while (!text.empty() && skin.text_width(text, style) > width) {
        text.remove_suffix(1);
    }

    return text;
}

// Returns `text` broken into the lines it takes at `width`, at least one. Lines break at spaces, as
// the games' own wrapped prints do; a word wider than the line stays whole on its own.
std::vector<std::string_view> wrap(const Skin& skin, std::string_view text, float width) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    std::size_t last_space = std::string_view::npos;

    // Walks the text once, breaking before the word that overflows a line.
    for (std::size_t n = 0; n < text.size(); ++n) {
        // A space is where the line may break next.
        if (text[n] == ' ') {
            last_space = n;
        }

        const std::string_view line = text.substr(start, n + 1 - start);

        // The word that overflows goes to the next line, from the last space.
        if (last_space != std::string_view::npos && last_space > start
            && skin.text_width(line, TextStyle::NORMAL) > width) {
            lines.push_back(text.substr(start, last_space - start));
            start = last_space + 1;
            last_space = std::string_view::npos;
        }
    }

    lines.push_back(text.substr(start));

    return lines;
}

// Returns whether a table's columns have any heading, which takes a line above its rows.
bool has_headings(const ScreenSpec& spec) {
    return std::any_of(spec.columns.begin(), spec.columns.end(), [](const Column& column) {
        return !column.label.empty();
    });
}

// Returns the height an item other than a table takes.
float fixed_height(const Skin& skin, const Item& item, float width) {
    // Texts wrap; the other kinds are one line each.
    if (item.kind == ItemKind::TEXT) {
        return static_cast<float>(wrap(skin, item.label, width).size()) * skin.line_height();
    }

    return item.kind == ItemKind::TABLE ? 0.0f : skin.line_height();
}

// Draws `rect`'s frame, PANEL_EDGE wide, in `colour`.
void frame(Skin& skin, const Rect& rect, std::uint32_t colour) {
    skin.rect(Rect{rect.x, rect.y, rect.w, PANEL_EDGE}, colour);
    skin.rect(Rect{rect.x, rect.y + rect.h - PANEL_EDGE, rect.w, PANEL_EDGE}, colour);
    skin.rect(Rect{rect.x, rect.y, PANEL_EDGE, rect.h}, colour);
    skin.rect(Rect{rect.x + rect.w - PANEL_EDGE, rect.y, PANEL_EDGE, rect.h}, colour);
}

// Draws an arrow centred in `track`'s width, its point at `tip_y`, pointing up when `up`: a
// triangle of SCROLL_ARROW_H one-pixel steps, each two pixels wider than the one before.
void arrow(Skin& skin, const Rect& track, float tip_y, bool up, std::uint32_t colour) {
    const float centre = track.x + track.w * 0.5f;

    // From the point, one step a pixel further on and two wider.
    for (int step = 0; step < static_cast<int>(SCROLL_ARROW_H); ++step) {
        const float width = 1.0f + 2.0f * static_cast<float>(step);

        const float y =
            up ? tip_y + static_cast<float>(step) : tip_y - static_cast<float>(step) - 1.0f;
        skin.rect(Rect{centre - width * 0.5f, y, width, 1.0f}, colour);
    }
}

// Draw and hit-test the same thumb, including its minimum height on long lists.
Rect scroll_thumb(const Rect& track, std::size_t first, std::size_t shown, std::size_t count) {
    // The thumb runs between the arrows' spaces.
    const float run_y = track.y + SCROLL_ARROW_SPACE;
    const float run = std::max(track.h - 2.0f * SCROLL_ARROW_SPACE, 1.0f);
    const float share = static_cast<float>(shown) / static_cast<float>(count);
    const float thumb = std::min(std::max(run * share, SCROLL_ARROW_SPACE), run);
    const std::size_t span = count - shown;
    const float at = (run - thumb) * static_cast<float>(first) / static_cast<float>(span);

    return Rect{
        track.x + SCROLL_THUMB_INSET, run_y + at, track.w - 2.0f * SCROLL_THUMB_INSET, thumb
    };
}

// Draws the scroll bar of a table showing `shown` of its `count` rows from `first`, over `track`
// (the rows' height): the panel's field framed by its edge, an arrow at each end that has rows
// past it, and between them a thumb the size of the page's share at the page's place.
void scroll_bar(
    Skin& skin, const Rect& track, std::size_t first, std::size_t shown, std::size_t count
) {
    const std::uint32_t fill = skin.colour(PanelPart::FILL);
    const std::uint32_t edge = skin.colour(PanelPart::EDGE);

    skin.rect(track, fill);
    frame(skin, track, edge);

    // Rows above the page: the arrow at the top; rows below it: the one at the bottom.
    if (first > 0) {
        arrow(skin, track, track.y + PANEL_EDGE + 1.0f, true, edge);
    }

    // A down arrow when rows follow the ones shown.
    if (first + shown < count) {
        arrow(skin, track, track.y + track.h - PANEL_EDGE - 1.0f, false, edge);
    }

    skin.rect(scroll_thumb(track, first, shown, count), edge);
}

}  // namespace

ScreenView::ScreenView(ScreenSpec spec, Rect area, Mode mode)
    : m_spec(std::move(spec)),
      m_area(area),
      m_panel(area),
      m_mode(mode),
      m_focus(m_spec.items.size()) {
    // A modal screen keeps its items off its panel's edges.
    if (m_mode == Mode::MODAL) {
        m_area = Rect{
            area.x + MODAL_MARGIN,
            area.y + MODAL_MARGIN,
            area.w - 2.0f * MODAL_MARGIN,
            area.h - 2.0f * MODAL_MARGIN
        };
    }

    m_values.resize(m_spec.items.size());

    // Each choice starts at its spec's value.
    for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
        m_values[n] = m_spec.items[n].value;

        // The cursor starts on the first button, choice or table, as the game's screens do.
        if (m_focus == m_spec.items.size() && m_spec.items[n].kind != ItemKind::TEXT) {
            m_focus = n;
        }
    }
}

int ScreenView::value(std::size_t item) const {
    return item < m_values.size() ? m_values[item] : 0;
}

bool ScreenView::set_value(std::string_view key, int value) {
    // The choice of that key; a value past its choices is held to them.
    for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
        const Item& item = m_spec.items[n];

        // Only the choice with that key takes the value.
        if (item.kind == ItemKind::CHOICE && item.key == key) {
            const int last = static_cast<int>(item.choices.size()) - 1;

            m_values[n] = value < 0 ? 0 : (value > last ? last : value);
            return true;
        }
    }

    return false;
}

bool ScreenView::set_text(std::string_view key, std::string_view text) {
    // The text of that key.
    for (Item& item : m_spec.items) {
        // The first text with that key takes the text.
        if (item.kind == ItemKind::TEXT && item.key == key) {
            item.label = text;
            return true;
        }
    }

    return false;
}

const Table* ScreenView::rows_of(std::size_t item, const Model& model) const {
    // Only a table item reads rows.
    if (item >= m_spec.items.size() || m_spec.items[item].kind != ItemKind::TABLE) {
        return nullptr;
    }

    return model.find(m_spec.items[item].key);
}

bool ScreenView::focusable(std::size_t item, const Model& model) const {
    const Item& spec = m_spec.items[item];

    // An empty table has no row to put the cursor on.
    if (spec.kind == ItemKind::TABLE) {
        const Table* table = rows_of(item, model);

        return table != nullptr && !table->rows().empty();
    }

    return spec.kind != ItemKind::TEXT;
}

std::size_t ScreenView::focusable_count(const Model& model) const {
    std::size_t count = 0;

    // Every item that could take the cursor now.
    for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
        count += focusable(n, model) ? 1 : 0;
    }

    return count;
}

void ScreenView::enter(bool from_top, const Model& model) {
    m_focus = m_spec.items.size();

    // The first item that takes the cursor from the top, or the last from the bottom.
    for (std::size_t k = 0; k < m_spec.items.size(); ++k) {
        const std::size_t n = from_top ? k : m_spec.items.size() - 1 - k;

        // Text never takes the cursor; an empty table neither.
        if (focusable(n, model)) {
            m_focus = n;
            break;
        }
    }

    const Table* table = rows_of(m_focus, model);
    const std::size_t count = table == nullptr ? 0 : table->rows().size();

    m_cursor = from_top || count == 0 ? 0 : count - 1;

    // The row entered is the one the cursor follows from now on.
    if (count != 0) {
        m_cursor_key = table->rows()[m_cursor].key;
        m_has_cursor_key = true;
    }
}

bool ScreenView::move_focus(int step, const Model& model) {
    std::size_t at = m_focus;

    // Walks from the focus towards the end `step` points at; it stops at the first taker or the end.
    for (;;) {
        // No item that way: the focus stays.
        if ((step < 0 && (at == 0 || at > m_spec.items.size()))
            || (step > 0 && at + 1 >= m_spec.items.size())) {
            return false;
        }

        at = step < 0 ? at - 1 : at + 1;

        // The first item that takes the cursor gets it.
        if (focusable(at, model)) {
            m_focus = at;
            return true;
        }
    }
}

void ScreenView::follow_rows(const Model& model) {
    const auto* table = rows_of(m_focus, model);
    if (!table) {
        // Keep the table's selection up to date while another item has focus.
        for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
            if ((table = rows_of(n, model))) {
                break;
            }
        }
        if (!table) {
            return;
        }
    }
    const auto count = table->rows().size();
    if (m_has_cursor_key) {
        m_cursor = table->follow(m_cursor_key, m_cursor);
    }

    // An empty table gives the focus up.
    if (count == 0) {
        m_cursor = 0;
        m_first = 0;
        cancel_drag();
        if (rows_of(m_focus, model) && !move_focus(1, model)) {
            move_focus(-1, model);
        }
        return;
    }

    m_cursor_key = table->rows()[m_cursor].key;
    m_has_cursor_key = true;
}

void ScreenView::scroll_to_cursor(std::size_t shown) {
    m_shown = std::max<std::size_t>(shown, 1);

    // Scrolled past the cursor: bring its row back to the top.
    if (m_cursor < m_first) {
        m_first = m_cursor;
    }

    // The cursor below the rows shown: bring its row to the bottom.
    if (m_cursor >= m_first + m_shown) {
        m_first = m_cursor + 1 - m_shown;
    }
}

std::vector<Placed> ScreenView::layout(const Skin& skin, const Model& model) const {
    std::vector<Placed> placed;
    const float line = skin.line_height();
    float y = m_area.y + (m_spec.title.empty() ? 0.0f : line * TITLE_LINES);
    float fixed = 0.0f;

    // The items other than the table take their own height first.
    for (const Item& item : m_spec.items) {
        fixed += fixed_height(skin, item, m_area.w);
    }

    // The table takes the height the other items leave, less its heading line.
    const float headings = has_headings(m_spec) ? line : 0.0f;
    const float table_height = std::max(m_area.y + m_area.h - y - fixed - headings, line);
    // A height of exactly n lines fits n rows, whatever the floats round it to.
    const auto fit_rows = static_cast<std::size_t>(table_height / line + ROUNDING);

    // Each item goes under the one before it.
    for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
        const Item& item = m_spec.items[n];
        Placed place{n, Rect{m_area.x, y, m_area.w, fixed_height(skin, item, m_area.w)}, 0, 0};

        // A table shows the spec's rows when they fit, else as many as fit.
        if (item.kind == ItemKind::TABLE) {
            const Table* table = rows_of(n, model);

            const std::size_t wanted =
                m_spec.rows > 0 ? static_cast<std::size_t>(m_spec.rows) : fit_rows;
            place.shown_rows = std::max<std::size_t>(std::min(wanted, fit_rows), 1);
            const std::size_t count = table == nullptr ? 0 : table->rows().size();

            // Without a headings line, a list longer than its page, or one with a limit to show
            // ("joined/MAX"), gives a row to its page count.
            const bool counted =
                count > place.shown_rows || (table != nullptr && table->capacity() > 0);

            // With no headings, the count line takes the last row's place.
            if (headings == 0.0f && counted && place.shown_rows > 1) {
                --place.shown_rows;
                place.rect.h += line;
            }

            place.first_row = m_first;

            // A table scrolled past its end after a refresh shows its last page.
            if (place.first_row + place.shown_rows > count) {
                place.first_row = count > place.shown_rows ? count - place.shown_rows : 0;
            }

            place.rect.h += headings + static_cast<float>(place.shown_rows) * line;
        }

        y += place.rect.h;
        placed.push_back(place);
    }

    return placed;
}

bool ScreenView::select_row(std::uint32_t key, const Model& model) {
    for (std::size_t n = 0; n < m_spec.items.size(); ++n) {
        const Table* table = rows_of(n, model);
        if (table != nullptr && table->find(key) < table->rows().size()) {
            m_focus = n;
            m_cursor_key = key;
            m_has_cursor_key = true;
            follow_rows(model);
            return true;
        }
    }

    return false;
}

std::size_t ScreenView::prepare(const Skin& skin, const Model& model) {
    follow_rows(model);
    for (const Placed& placed : layout(skin, model)) {
        if (m_spec.items[placed.item].kind == ItemKind::TABLE) {
            m_first = placed.first_row;
            scroll_to_cursor(placed.shown_rows);
            return placed.shown_rows;
        }
    }

    return 0;
}

bool ScreenView::drag(float x, float y, bool pressed, bool held, const Model& model, Skin& skin) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        cancel_drag();
        return false;
    }
    if (pressed || !held) {
        m_drag_offset = -1.0f;
    }
    if (!pressed && m_drag_offset < 0.0f) {
        return false;
    }
    prepare(skin, model);
    if (!pressed && m_drag_offset < 0.0f) {
        return false;
    }
    for (const Placed& place : layout(skin, model)) {
        const Table* table = rows_of(place.item, model);
        if (!table || table->rows().size() <= place.shown_rows) {
            continue;
        }
        const auto count = table->rows().size();
        const float line = skin.line_height();
        const Rect track{
            place.rect.x + place.rect.w - SCROLL_BAR_W,
            place.rect.y + (has_headings(m_spec) ? line : 0.0f),
            SCROLL_BAR_W,
            line * static_cast<float>(place.shown_rows)
        };
        const auto thumb = scroll_thumb(track, m_first, place.shown_rows, count);
        if (pressed) {
            // Include the thumb's horizontal padding so it is easy to grab.
            if (x < track.x || x >= track.x + track.w || y < thumb.y || y >= thumb.y + thumb.h) {
                return false;
            }
            m_drag_offset = y - thumb.y;
            m_focus = place.item;
        }
        const float travel = track.h - 2.0f * SCROLL_ARROW_SPACE - thumb.h;
        if (travel > 0.0f) {
            const float offset = y - m_drag_offset - track.y - SCROLL_ARROW_SPACE;
            const float share = std::clamp(offset / travel, 0.0f, 1.0f);
            m_first = static_cast<std::size_t>(
                share * static_cast<float>(count - place.shown_rows) + 0.5f
            );
            // Keep the same player until that row leaves the window.
            const auto row = std::clamp(m_cursor, m_first, m_first + place.shown_rows - 1);
            if (row != m_cursor) {
                m_cursor = row;
                m_cursor_key = table->rows()[row].key;
                m_has_cursor_key = true;
                skin.sound(Sound::MOVE);
            }
        }
        return true;
    }
    m_drag_offset = -1.0f;
    return false;
}

Event ScreenView::point(float x, float y, const Model& model, Skin& skin) {
    prepare(skin, model);
    const auto old_focus = m_focus;
    const auto old_cursor = m_cursor;
    for (const Placed& place : layout(skin, model)) {
        const auto& rect = place.rect;
        if (!rect.contains(x, y) || !focusable(place.item, model)) {
            continue;
        }
        Event event = Event::CROSS;
        const auto& item = m_spec.items[place.item];
        if (item.kind == ItemKind::TABLE) {
            const Table* table = rows_of(place.item, model);
            const float top = rect.y + (has_headings(m_spec) ? skin.line_height() : 0);
            if (!table || y < top) {
                return Event::NONE;
            }
            const auto line = static_cast<std::size_t>((y - top) / skin.line_height());
            const auto row = place.first_row + line;
            if (line >= place.shown_rows || row >= table->rows().size()) {
                return Event::NONE;
            }
            if (table->rows().size() > place.shown_rows && x >= rect.x + rect.w - SCROLL_BAR_W) {
                const Rect track{
                    rect.x + rect.w - SCROLL_BAR_W,
                    top,
                    SCROLL_BAR_W,
                    skin.line_height() * static_cast<float>(place.shown_rows)
                };
                const auto thumb =
                    scroll_thumb(track, place.first_row, place.shown_rows, table->rows().size());
                event = y < thumb.y ? Event::L1 : Event::R1;
            } else {
                m_cursor = row;
                m_cursor_key = table->rows()[row].key;
                m_has_cursor_key = true;
            }
        } else if (item.kind == ItemKind::CHOICE) {
            event = x < rect.x + rect.w * CHOICE_VALUE_AT ? Event::LEFT : Event::RIGHT;
        }
        m_focus = place.item;
        if (m_focus != old_focus || m_cursor != old_cursor) {
            skin.sound(Sound::MOVE);
        }
        return event;
    }
    return Event::NONE;
}

bool ScreenView::fits(const Skin& skin, const Model& model) const {
    if (m_area.w <= 0 || m_area.h <= 0 || !(skin.line_height() > 0)) {
        return false;
    }
    for (const auto& place : layout(skin, model)) {
        if (place.rect.y + place.rect.h > m_area.y + m_area.h + ROUNDING) {
            return false;
        }
    }
    return true;
}

bool ScreenView::scroll(float x, float y, int rows, const Model& model, Skin& skin) {
    prepare(skin, model);
    for (const auto& place : layout(skin, model)) {
        const auto* table = rows_of(place.item, model);
        if (!table || table->rows().empty() || !place.rect.contains(x, y)) {
            continue;
        }
        // Scrolling a table never wraps onto a button or snaps to the mouse's row.
        const auto count = table->rows().size();
        const auto last = count - std::min(count, place.shown_rows);
        const auto old = m_first;
        const auto cursor = m_cursor;
        const auto shift = [rows](std::size_t at, std::size_t limit) {
            const auto next = static_cast<std::int64_t>(at) + rows;
            return std::min(limit, static_cast<std::size_t>(std::max<std::int64_t>(next, 0)));
        };
        m_focus = place.item;
        m_first = shift(place.first_row, last);
        m_cursor = shift(m_cursor, count - 1);
        scroll_to_cursor(place.shown_rows);
        m_cursor_key = table->rows()[m_cursor].key;
        m_has_cursor_key = true;
        if (m_first != old || m_cursor != cursor) {
            skin.sound(Sound::MOVE);
        }
        return true;
    }
    return false;
}

Outcome ScreenView::handle(Event event, const Model& model, Skin& skin) {
    prepare(skin, model);

    // A physical navigation event takes over the current selection.
    if (event != Event::NONE) {
        cancel_drag();
    }
    // Each event moves the cursor, steps a choice or chooses.
    switch (event) {
        case Event::HOME:
        case Event::END: {
            enter(event == Event::HOME, model);
            prepare(skin, model);
            Outcome out;
            out.consumed = m_focus < m_spec.items.size() || m_mode == Mode::MODAL;
            return out;
        }
        case Event::NEXT:
        case Event::PREVIOUS: {
            Outcome out;
            out.consumed = move_focus(event == Event::NEXT ? 1 : -1, model);
            if (out.consumed) {
                follow_rows(model);
                skin.sound(Sound::MOVE);
            } else if (m_mode == Mode::MODAL) {
                enter(event == Event::NEXT, model);
                out.consumed = true;
            }
            return out;
        }
        case Event::UP:
            return handle_vertical(-1, model, skin);
        case Event::DOWN:
            return handle_vertical(1, model, skin);
        case Event::L1:
            return handle_page(-1, model, skin);
        case Event::R1:
            return handle_page(1, model, skin);
        case Event::LEFT:
            return step_choice(-1, skin);
        case Event::RIGHT:
            return step_choice(1, skin);
        case Event::CROSS:
            return handle_cross(model, skin);
        case Event::TRIANGLE: {
            Outcome outcome;

            // A modal screen goes back itself; an overlay leaves Triangle to the game's screen.
            if (m_mode == Mode::MODAL) {
                skin.sound(Sound::BACK);
                outcome.consumed = true;
                outcome.action = Action{ActionKind::BACK, {}};
            }

            return outcome;
        }
        // The rest are the game's on an overlay, nothing on a modal screen.
        case Event::NONE:
        case Event::CIRCLE:
        case Event::SQUARE:
        case Event::START:
        case Event::SELECT: {
            Outcome outcome;
            outcome.consumed = m_mode == Mode::MODAL && event != Event::NONE;
            return outcome;
        }
    }

    return Outcome{};
}

Outcome ScreenView::handle_vertical(int step, const Model& model, Skin& skin) {
    const Table* table = rows_of(m_focus, model);
    Outcome outcome;

    // In a table the cursor moves first; at its ends the focus goes to the item beyond.
    if (table != nullptr && !table->rows().empty()) {
        const std::size_t count = table->rows().size();
        const bool at_end = step < 0 ? m_cursor == 0 : m_cursor + 1 >= count;

        // Within the table: one row.
        if (!at_end) {
            m_cursor = step < 0 ? m_cursor - 1 : m_cursor + 1;
        } else if (!move_focus(step, model)) {
            // A table alone on its screen (or modal) wraps round, as the games' lists do; else the
            // press leaves it for the game's own widgets around it.
            if (m_mode == Mode::OVERLAY && (!m_wrap || focusable_count(model) > 1)) {
                return outcome;
            }

            m_cursor = step < 0 ? count - 1 : 0;
        }

        m_cursor_key = table->rows()[std::min(m_cursor, count - 1)].key;
        m_has_cursor_key = true;
        scroll_to_cursor(m_shown);
        skin.sound(Sound::MOVE);
        outcome.consumed = true;
        return outcome;
    }

    // Between items. An overlay with nowhere to go hands the press to the game.
    if (move_focus(step, model)) {
        skin.sound(Sound::MOVE);
        outcome.consumed = true;
        return outcome;
    }

    outcome.consumed = m_mode == Mode::MODAL;

    return outcome;
}

Outcome ScreenView::handle_page(int step, const Model& model, Skin& skin) {
    const Table* table = rows_of(m_focus, model);
    Outcome outcome;

    // L1 and R1 page only a table under the cursor.
    if (table == nullptr || table->rows().empty()) {
        outcome.consumed = m_mode == Mode::MODAL;
        return outcome;
    }

    const std::size_t count = table->rows().size();
    const std::size_t old_cursor = m_cursor;

    // A page back stops at the first row, a page on at the last.
    if (step < 0) {
        m_cursor = m_cursor > m_shown ? m_cursor - m_shown : 0;
        m_first = m_first > m_shown ? m_first - m_shown : 0;
    } else {
        m_cursor = std::min(m_cursor + m_shown, count - 1);
        m_first = std::min(m_first + m_shown, count > m_shown ? count - m_shown : 0);
    }

    scroll_to_cursor(m_shown);
    m_cursor_key = table->rows()[m_cursor].key;
    m_has_cursor_key = true;

    // A page that moved nothing says so, as the games refuse at a list's end.
    skin.sound(m_cursor == old_cursor ? Sound::DENIED : Sound::MOVE);
    outcome.consumed = true;

    return outcome;
}

Outcome ScreenView::step_choice(int step, Skin& skin) {
    Outcome outcome;

    // Left and Right only step a choice; on an overlay they are the game's otherwise.
    if (m_focus >= m_spec.items.size() || m_spec.items[m_focus].kind != ItemKind::CHOICE) {
        outcome.consumed = m_mode == Mode::MODAL;
        return outcome;
    }

    const Item& item = m_spec.items[m_focus];
    const int count = static_cast<int>(item.choices.size());

    m_values[m_focus] = (m_values[m_focus] + step + count) % count;
    skin.sound(Sound::MOVE);
    outcome.consumed = true;
    outcome.item = m_focus;
    outcome.action = item.action;
    outcome.value = m_values[m_focus];

    return outcome;
}

Outcome ScreenView::handle_cross(const Model& model, Skin& skin) {
    Outcome outcome;

    // Nothing under the cursor: the game's screen may still use Cross.
    if (m_focus >= m_spec.items.size()) {
        outcome.consumed = m_mode == Mode::MODAL;
        return outcome;
    }

    const Item& item = m_spec.items[m_focus];

    // A table that only shows rows (a scoreboard) leaves Cross to the game's screen under it.
    if (item.kind == ItemKind::TABLE && item.action.kind == ActionKind::NONE
        && m_mode == Mode::OVERLAY) {
        return outcome;
    }

    // Cross steps a choice on, around its end.
    if (item.kind == ItemKind::CHOICE) {
        return step_choice(1, skin);
    }

    outcome.consumed = true;
    outcome.item = m_focus;
    outcome.action = item.action;
    const Table* table = rows_of(m_focus, model);

    // A table's action names the row under the cursor; a disabled row refuses.
    if (item.kind == ItemKind::TABLE && (table == nullptr || m_cursor >= table->rows().size())) {
        outcome.action = {};
    } else if (table != nullptr && m_cursor < table->rows().size()) {
        const Row& row = table->rows()[m_cursor];

        outcome.row_key = row.key;
        outcome.row = m_cursor;

        // A disabled row, or a game that is full, refuses Cross.
        if (!row.enabled) {
            outcome.action = Action{};
        }
    }

    // A Game action is answered by the game's own sound when the binding hands it on.
    if (outcome.action.kind == ActionKind::NONE) {
        skin.sound(Sound::DENIED);
    } else if (outcome.action.kind != ActionKind::GAME) {
        skin.sound(outcome.action.kind == ActionKind::BACK ? Sound::BACK : Sound::SELECT);
    }

    return outcome;
}

void ScreenView::draw(Skin& skin, const Model& model) {
    follow_rows(model);

    // A screen with no game screen under it brings its own panel.
    if (m_mode == Mode::MODAL) {
        draw_panel(skin);
    }

    // The title line, when the description gives one.
    if (!m_spec.title.empty()) {
        skin.text(
            m_area.x,
            m_area.y,
            fit(skin, m_spec.title, m_area.w, TextStyle::TITLE),
            TextStyle::TITLE
        );
    }

    // Each item is drawn at the place the layout gives it.
    for (const Placed& placed : layout(skin, model)) {
        // Scroll before drawing, so the cursor's row is on the picture.
        if (m_spec.items[placed.item].kind == ItemKind::TABLE) {
            m_first = placed.first_row;
            scroll_to_cursor(placed.shown_rows);
        }

        draw_item(skin, model, placed);
    }
}

void ScreenView::draw_panel(Skin& skin) const {
    const Rect& p = m_panel;
    const std::uint32_t edge = skin.colour(PanelPart::EDGE);

    skin.rect(p, skin.colour(PanelPart::FILL));
    frame(skin, p, edge);
}

void ScreenView::draw_item(Skin& skin, const Model& model, const Placed& placed) {
    const Item& item = m_spec.items[placed.item];
    const bool focused = m_active && placed.item == m_focus;
    const Rect& rect = placed.rect;

    // Each kind of item draws its own way.
    switch (item.kind) {
        case ItemKind::TEXT: {
            float y = rect.y;

            // A text wraps at the screen's width, a line a row.
            for (const std::string_view line : wrap(skin, item.label, rect.w)) {
                skin.text(rect.x, y, fit(skin, line, rect.w, TextStyle::NORMAL), TextStyle::NORMAL);
                y += skin.line_height();
            }

            break;
        }
        case ItemKind::BUTTON:
            // The bar sits behind the component under the cursor, as in the game's menus.
            if (focused) {
                skin.highlight(rect);
            }

            {
                const auto style = focused ? TextStyle::FOCUSED : TextStyle::NORMAL;
                skin.text(rect.x, rect.y, fit(skin, item.label, rect.w, style), style);
            }
            break;
        case ItemKind::CHOICE: {
            const TextStyle style = focused ? TextStyle::FOCUSED : TextStyle::NORMAL;
            const std::size_t choice = static_cast<std::size_t>(m_values[placed.item]);

            // The bar behind the choice under the cursor.
            if (focused) {
                skin.highlight(rect);
            }

            const float split = rect.w * CHOICE_VALUE_AT;
            skin.text(rect.x, rect.y, fit(skin, item.label, split - COLUMN_GAP, style), style);
            skin.text(
                rect.x + split,
                rect.y,
                fit(skin, item.choices[choice], rect.w - split, style),
                style
            );
            break;
        }
        case ItemKind::TABLE:
            draw_table(skin, rows_of(placed.item, model), placed);
            break;
    }
}

void ScreenView::set_heading(std::string_view field, std::string_view label) {
    for (auto& column : m_spec.columns) {
        if (column.field == field && column.label.empty()) {
            column.label = label;
        }
    }
}

namespace {

// Disc names can be separate widgets. Keep their marks in the gutter and leave the name untouched.
float row_marks(Skin& skin, const Row& row, float x, float y, float line, float width) {
    constexpr std::uint32_t kGold = 0x8066CCFFu;
    const int marks[] =
        {row.local ? MPUI_SELF : MPUI_NONE,
         row.team >= 0 ? MPUI_TEAM + row.team : MPUI_NONE,
         row.platform,
         row.input,
         row.voice};
    const auto count =
        std::count_if(std::begin(marks), std::end(marks), [](int id) { return id >= 0; });
    if (!count || width < 1) {
        return 0;
    }
    const float side = std::min(line * .85f, width / static_cast<float>(count));
    float used = 0;
    for (int mark : marks) {
        if (mark >= 0) {
            const auto ink = mark >= MPUI_TEAM ? row.accent : kGold;
            skin.badge({x + used, y + (line - side) / 2, side, side}, mark, ink);
            used += side;
        }
    }
    return used;
}

}  // namespace

void ScreenView::draw_table(Skin& skin, const Table* table, const Placed& placed) {
    const float line = skin.line_height();
    const Rect& rect = placed.rect;
    const std::size_t count = table == nullptr ? 0 : table->rows().size();
    const bool focused = m_active && placed.item == m_focus;
    float y = rect.y;
    std::vector<float> column_x;
    float x = rect.x;

    // A list longer than its page keeps its right edge for the scroll bar: the last column and the
    // cursor's bar end a column gap before it. The columns stay where they are, under their
    // headings, whether the list scrolls or not.
    const bool scrolls = count > placed.shown_rows;
    const float rows_w = scrolls ? rect.w - SCROLL_BAR_W - COLUMN_GAP : rect.w;

    // Each column starts where the one before it ends, by its share of the width.
    for (const Column& column : m_spec.columns) {
        column_x.push_back(x);
        x += rect.w * static_cast<float>(column.width) / PERCENT;
    }

    column_x.push_back(rect.x + rows_w);

    // Leave the entire last heading legible when there is no room for the count.
    float heading_end = rect.x;
    if (has_headings(m_spec)) {
        // Each heading is cut to its column.
        for (std::size_t n = 0; n < m_spec.columns.size(); ++n) {
            const float width = column_x[n + 1] - column_x[n] - COLUMN_GAP;

            const auto heading = fit(skin, m_spec.columns[n].label, width, TextStyle::HEADING);
            if (!heading.empty()) {
                heading_end = column_x[n] + skin.text_width(heading, TextStyle::HEADING);
                skin.text(column_x[n], y, heading, TextStyle::HEADING);
            }
        }

        y += line;
    }

    // A list that shrank under a scrolled table shows its last page.
    if (m_first + placed.shown_rows > count) {
        m_first = count > placed.shown_rows ? count - placed.shown_rows : 0;
    }

    // The rows a page above or below the ones shown are marked, with "first-last / count", and the
    // room's count with its limit ("joined/MAX") when the table knows one.
    const std::size_t capacity = table == nullptr ? 0 : table->capacity();

    // Marked only when rows are off the page or the room has a limit.
    if (count > placed.shown_rows || capacity > 0) {
        const std::size_t last = std::min(m_first + placed.shown_rows, count);
        std::string where = capacity > 0 ? std::format("{}/{}", count, capacity) : std::string();

        // A list longer than its page also says which rows are on it.
        if (count > placed.shown_rows) {
            where = std::format("{}-{} / {}", m_first + 1, last, count)
                    + (capacity > 0 ? std::format("  {}/{}", count, capacity) : std::string());
        }

        const float width = skin.text_width(where, TextStyle::HEADING);
        const float rows_end = y + line * static_cast<float>(placed.shown_rows);
        const float count_y = has_headings(m_spec) ? rect.y : rows_end;

        // On the headings line when there is one, else on the line the layout gave under the rows.
        if (count_y + line <= rect.y + rect.h + ROUNDING && width <= rect.w
            && (!has_headings(m_spec) || heading_end + COLUMN_GAP <= rect.x + rect.w - width)) {
            skin.text(rect.x + rect.w - width, count_y, where, TextStyle::HEADING);
        }
    }

    // A list longer than its page has a scroll bar on its right, the rows' height.
    if (scrolls) {
        const Rect track{
            rect.x + rect.w - SCROLL_BAR_W,
            y,
            SCROLL_BAR_W,
            line * static_cast<float>(placed.shown_rows)
        };
        scroll_bar(skin, track, m_first, placed.shown_rows, count);
    }

    // Only the page of rows shown is drawn.
    for (std::size_t n = m_first; n < count && n < m_first + placed.shown_rows; ++n) {
        const Row& row = table->rows()[n];
        const bool under_cursor = focused && n == m_cursor;
        TextStyle style = under_cursor ? TextStyle::FOCUSED : TextStyle::NORMAL;

        // A row that refuses Cross is dim, under the cursor or not.
        if (!row.enabled) {
            style = TextStyle::DISABLED;
        }

        // The bar behind the row under the cursor.
        if (under_cursor) {
            skin.highlight(Rect{rect.x, y, rows_w, line});
        }

        if (row.local) {
            style = TextStyle::LOCAL;
        }
        if (row.accent && row.team < 0) {
            skin.rect(Rect{rect.x - 6.0f, y + 1.0f, 4.0f, line - 2.0f}, row.accent);
        }

        // Each cell is cut to its column.
        for (std::size_t c = 0; c < m_spec.columns.size(); ++c) {
            const float width = column_x[c + 1] - column_x[c] - COLUMN_GAP;

            const auto& field = m_spec.columns[c].field;
            const auto value = row.cell(field);
            float inset = 0;
            std::string label;
            if (field == "name" && (row.team >= 0 || row.platform >= 0)) {
                if (value.empty() && rect.x >= 42) {
                    row_marks(skin, row, 2, y, line, rect.x - 6);
                } else {
                    inset = row_marks(skin, row, column_x[c], y, line, width * .42f) + 2;
                }
                // The game's own name widget fills an empty cell on the staging page.
                if (!row.device.empty() && !value.empty()) {
                    label = std::format("{} {}", row.device, value);
                }
            }
            const auto text = label.empty() ? value : std::string_view(label);
            skin.text(column_x[c] + inset, y, fit(skin, text, width - inset, style), style);
        }

        y += line;
    }
}

ScreenSpec notice_screen(std::string text) {
    ScreenSpec spec;

    spec.id = NOTICE_SCREEN;
    Item message;

    message.kind = ItemKind::TEXT;
    message.label = std::move(text);
    Item ok;

    ok.kind = ItemKind::BUTTON;
    ok.label = NOTICE_BUTTON;
    ok.action = Action{ActionKind::BACK, {}};
    spec.items = {message, ok};

    return spec;
}

}  // namespace openrac::mpui
