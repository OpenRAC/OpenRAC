// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <utility>

#include "mpui/front/keys.h"
#include "mpui/front/text_edit.h"
#include "mpui/front/words.h"

namespace openrac::mpui::front {
namespace {

constexpr std::uint32_t kArrows = PRESS_UP | PRESS_DOWN | PRESS_LEFT | PRESS_RIGHT;
// A finger that moved this far from where it went down is dragging, not tapping.
constexpr float kDragUnits = 6.0f;
// The scroll bar's width, and the shortest thumb a finger can still take.
constexpr float kScrollBar = 3.0f;
constexpr float kShortestThumb = 16.0f;
// Frames after which the state of a control that is gone is forgotten.
constexpr std::uint64_t kForgetFrames = 1800;
// How far a popup rises while it opens, and a screen slides.
constexpr float kPopupRise = 10.0f;
constexpr float kScreenSlide = 6.0f;
// The two arrows beside an option's value, and a slider's track.
constexpr float kStepArrows = 20.0f;
constexpr float kTrack = 110.0f;

constexpr TextStyle kHeadingStyle{Font::WIDE, theme::kHeading};
constexpr TextStyle kBodyStyle{Font::PLAIN, theme::kBody};
constexpr TextStyle kSmallStyle{Font::PLAIN, theme::kSmall};

// Returns the colour of a control's text.
Colour text_colour(const Item& item, Colour normal) {
    // Grey also under the bar: the game's own menus let it stand there.
    if (!item.enabled) {
        return theme::kDisabled;
    }

    return item.focused ? theme::kBright : normal;
}

// Returns how far two ranges are apart, 0 when they meet.
float apart(float a0, float a1, float b0, float b1) {
    return std::max({0.0f, b0 - a1, a0 - b1});
}

}  // namespace

Id make_id(std::string_view name, std::uint64_t key) {
    // FNV-1a over the name, then over the key's bytes.
    std::uint32_t hash = 2166136261u;

    for (const char c : name) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    }
    for (int shift = 0; shift < 64; shift += 8) {
        hash = (hash ^ static_cast<std::uint32_t>((key >> shift) & 0xFFu)) * 16777619u;
    }

    // 0 names no control.
    return hash != 0 ? hash : 1;
}

// ---- The frame ----

void Ui::begin(Canvas& canvas, const Input& input) {
    m_painters.clear();
    m_painters.emplace_back(canvas);
    m_painter = &m_painters.back();
    m_input = input;
    ++m_frame;
    m_time += input.seconds;
    m_presses = input.presses | std::exchange(m_injected, 0u);
    m_top = m_order.empty() ? 0 : m_order.back();
    m_order.clear();
    m_stack.clear();
    m_hints.clear();
    m_hovered = find_hovered();

    if (input.pointer_pressed) {
        m_pressed = m_hovered;
        m_pressed_at = input.pointer;
        m_dragged = false;
    } else if (input.pointer_down && !m_dragged) {
        m_dragged = std::abs(input.pointer.x - m_pressed_at.x) > kDragUnits
                    || std::abs(input.pointer.y - m_pressed_at.y) > kDragUnits;
    }

    // The pointer takes the selection when it moves, never by lying still under a moving list.
    const bool points = input.pointer_pressed || (input.pointer_moved && !input.pointer_down);

    if (points && m_hovered != 0) {
        LayerState& layer = m_layers[m_top];

        for (const Entry& entry : layer.entries) {
            if (entry.id == m_hovered && entry.enabled) {
                layer.focus = m_hovered;
                layer.wanted = 0;
            }
        }
    }
}

Id Ui::find_hovered() {
    if (!m_input.has_pointer || m_top == 0) {
        return 0;
    }

    const std::vector<Entry>& entries = m_layers[m_top].entries;

    // What was drawn last lies on top.
    for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
        if (entry->area.contains(m_input.pointer)) {
            return entry->id;
        }
    }

    return 0;
}

void Ui::end() {
    // A field that is gone is no longer being typed in. One just asked for is drawn a frame later.
    if (m_edit.id != 0 && m_edit.seen + 1 < m_frame) {
        stop_editing();
    }

    if (!m_input.pointer_down) {
        m_pressed = 0;
    }

    // What has not been drawn for a while is forgotten.
    const auto old = [this](const auto& entry) {
        return entry.second.seen + kForgetFrames < m_frame;
    };
    std::erase_if(m_layers, old);
    std::erase_if(m_lists, old);
    std::erase_if(m_motions, old);
}

void Ui::begin_layer(std::string_view name, bool popup) {
    const Id id = make_id(name);
    LayerState& layer = m_layers[id];
    const Id open = make_id("open", id);

    // A layer that was away opens again from the start.
    if (layer.seen + 1 != m_frame) {
        m_motions[open] = {0.0f, m_frame};
    }

    layer.seen = m_frame;
    layer.entries.clear();
    m_stack.push_back(id);
    m_order.push_back(id);
    m_reading = id == m_top;

    const float shown = glide(open, 1.0f, theme::kEase);

    // The dimming goes past the picture's sides, over the whole window.
    if (popup) {
        const Area whole = m_painter->picture().inset(-kWideWidth, 0.0f);
        m_painter->fill(whole, theme::kScrim.faded(shown));
    }

    m_painter->push(shown, 0.0f, (1.0f - shown) * (popup ? kPopupRise : kScreenSlide));
}

void Ui::end_layer() {
    // An unmatched end leaves the frame as it is.
    if (m_stack.empty()) {
        return;
    }

    LayerState& layer = m_layers[m_stack.back()];
    const auto find = [&layer](Id id) {
        return std::find_if(layer.entries.begin(), layer.entries.end(), [id](const Entry& entry) {
            return entry.id == id && entry.enabled;
        });
    };

    if (m_reading && !editing()) {
        navigate(layer, m_presses);
    }
    if (layer.wanted != 0 && find(layer.wanted) != layer.entries.end()) {
        layer.focus = std::exchange(layer.wanted, 0);
    }

    // A selection whose control is gone goes to the nearest one left.
    if (const auto entry = find(layer.focus); entry != layer.entries.end()) {
        layer.focus_area = entry->area;
    } else {
        float best = 1e9f;

        for (const Entry& each : layer.entries) {
            const float distance = std::abs(each.area.middle_y() - layer.focus_area.middle_y())
                                   + std::abs(each.area.middle_x() - layer.focus_area.middle_x());

            if (each.enabled && distance < best) {
                best = distance;
                layer.focus = each.id;
            }
        }
    }

    m_stack.pop_back();
    m_painter->pop();
    m_reading = !m_stack.empty() && m_stack.back() == m_top;
}

bool Ui::take(std::uint32_t press) {
    // Presses are the top layer's alone, and a field being typed in keeps them.
    if (!m_reading || (m_presses & press) == 0) {
        return false;
    }

    m_presses &= ~press;

    return true;
}

// ---- The selection ----

Item Ui::item(Id id, const Area& area, bool enabled, bool bar) {
    Item out;
    out.enabled = enabled;

    // A control outside a layer is only a drawing.
    if (m_stack.empty()) {
        return out;
    }

    LayerState& layer = m_layers[m_stack.back()];
    layer.entries.push_back({id, area, enabled, 0});
    out.focused = layer.focus == id;
    out.hovered = m_reading && m_hovered == id;
    out.held = m_reading && m_pressed == id && m_input.pointer_down;

    if (out.focused && bar) {
        draw_bar(area, enabled);
    } else if (out.hovered && enabled) {
        m_painter->fill(area, theme::kBarHover);
    }

    const bool clicked = m_reading && m_input.pointer_released && m_pressed == id && !m_dragged
                         && area.contains(m_input.pointer);
    // While a field is typed in, only the on-screen keys answer the pad.
    const bool pressed = out.focused && (!editing() || m_edit.keys) && take(PRESS_ACCEPT);

    if (clicked || pressed) {
        out.chosen = enabled;
        sound(enabled ? SOUND_SELECT : SOUND_DENIED);
    }

    return out;
}

void Ui::focus(Id id) {
    if (!m_stack.empty()) {
        m_layers[m_stack.back()].wanted = id;
    }
}

void Ui::focus_first(Id id) {
    if (!m_stack.empty() && m_layers[m_stack.back()].focus == 0) {
        m_layers[m_stack.back()].wanted = id;
    }
}

bool Ui::focused(Id id) const {
    if (m_stack.empty()) {
        return false;
    }

    const auto layer = m_layers.find(m_stack.back());

    return layer != m_layers.end() && layer->second.focus == id;
}

const Ui::Entry* Ui::nearest(const LayerState& layer, const Area& from, std::uint32_t press) const {
    const bool upright = (press & (PRESS_UP | PRESS_DOWN)) != 0;
    const float way = (press & (PRESS_DOWN | PRESS_RIGHT)) != 0 ? 1.0f : -1.0f;
    const Entry* best = nullptr;
    float best_score = 1e9f;

    for (const Entry& entry : layer.entries) {
        const Area& to = entry.area;
        const float ahead =
            way * (upright ? to.middle_y() - from.middle_y() : to.middle_x() - from.middle_x());
        const float gap = upright ? apart(from.y, from.bottom(), to.y, to.bottom())
                                  : apart(from.x, from.right(), to.x, to.right());

        // Only what lies wholly that way: a wide control beside this one is not above it.
        if (!entry.enabled || entry.id == layer.focus || ahead < 1.0f
            || (gap <= 0.0f && ahead < (upright ? to.h : to.w) * 0.4f)) {
            continue;
        }

        const float aside = upright ? apart(from.x, from.right(), to.x, to.right())
                                    : apart(from.y, from.bottom(), to.y, to.bottom());
        const float middles = upright ? std::abs(to.middle_x() - from.middle_x())
                                      : std::abs(to.middle_y() - from.middle_y());
        const float score = gap + aside * 3.0f + (aside > 0.0f ? 40.0f : 0.0f) + middles * 0.05f;

        if (score < best_score) {
            best_score = score;
            best = &entry;
        }
    }

    return best;
}

void Ui::navigate(LayerState& layer, std::uint32_t press) {
    const auto here =
        std::find_if(layer.entries.begin(), layer.entries.end(), [&layer](const Entry& entry) {
            return entry.id == layer.focus;
        });

    // Tab goes through the controls in the order they were drawn.
    if ((press & (PRESS_NEXT | PRESS_PREVIOUS)) != 0 && !layer.entries.empty()) {
        const auto count = static_cast<std::ptrdiff_t>(layer.entries.size());
        const std::ptrdiff_t step = (press & PRESS_NEXT) != 0 ? 1 : count - 1;
        std::ptrdiff_t at = here != layer.entries.end() ? here - layer.entries.begin() : 0;

        for (std::ptrdiff_t tries = 0; tries < count; ++tries) {
            at = (at + step) % count;

            // A list is one stop, not one for each of its rows.
            const Entry& entry = layer.entries[static_cast<std::size_t>(at)];
            const bool same_list =
                here != layer.entries.end() && here->list != 0 && here->list == entry.list;

            if (entry.enabled && !same_list) {
                layer.focus = entry.id;
                sound(SOUND_MOVE);
                return;
            }
        }
    }

    if ((press & kArrows) == 0 || here == layer.entries.end()) {
        return;
    }

    const Entry from = *here;
    const Entry* to = nearest(layer, from.area, press & kArrows);

    // Past the last control up or down, the selection comes in again at the other end.
    if (to == nullptr && (press & (PRESS_UP | PRESS_DOWN)) != 0) {
        const bool down = (press & PRESS_DOWN) != 0;

        for (const Entry& entry : layer.entries) {
            const bool same_column =
                apart(from.area.x, from.area.right(), entry.area.x, entry.area.right()) <= 0.0f;
            const bool further =
                to == nullptr || (down ? entry.area.y < to->area.y : entry.area.y > to->area.y);

            if (entry.enabled && same_column && further && entry.id != from.id) {
                to = &entry;
            }
        }

        // Round a list on its own: its first or last row, which may not be drawn now.
        if (from.list != 0 && (to == nullptr || to->list == from.list)) {
            ListState& list = m_lists[from.list];
            list.cursor = down ? 0 : std::max(list.count - 1, 0);
            list.has_key = false;
            sound(SOUND_MOVE);
            return;
        }
    }

    if (to != nullptr) {
        layer.focus = to->id;
        sound(SOUND_MOVE);
    }
}

void Ui::draw_bar(const Area& area, bool enabled) {
    const Id layer = m_stack.back();
    const Id moves[4] =
        {make_id("bar x", layer),
         make_id("bar y", layer),
         make_id("bar w", layer),
         make_id("bar h", layer)};
    // The bar slides from control to control, and stands at once where a list scrolls under it.
    const bool scrolling = m_input.wheel != 0.0f || m_input.pointer_down;
    const float seconds = scrolling ? 0.0f : theme::kQuick;
    const Area bar{
        glide(moves[0], area.x, seconds),
        glide(moves[1], area.y, seconds),
        glide(moves[2], area.w, seconds),
        glide(moves[3], area.h, seconds)
    };
    // Flat gold, clear of the lines over and under the row, as the game's bar is.
    const float strength = (m_reading ? 1.0f : 0.5f) * (enabled ? 1.0f : 0.5f);
    const float room = std::min(bar.h * 0.1f, 2.4f);
    m_painter->fill({bar.x, bar.y + room, bar.w, bar.h - 2.3f * room}, theme::kBar.faded(strength));
}

float Ui::glide(Id id, float target, float seconds) {
    return glide_from(id, target, target, seconds);
}

float Ui::glide_from(Id id, float from, float target, float seconds) {
    const auto [motion, fresh] = m_motions.try_emplace(id, Motion{from, m_frame});
    Motion& m = motion->second;

    // One that was not followed last frame starts over.
    if (!fresh && m.seen + 1 < m_frame) {
        m.value = from;
    }

    m.seen = m_frame;

    if (seconds <= 0.0f || std::abs(target - m.value) < 0.002f) {
        m.value = target;
    } else {
        m.value += (target - m.value) * (1.0f - std::exp(-3.0f * m_input.seconds / seconds));
    }

    return m.value;
}

std::uint32_t Ui::take_sounds() {
    return std::exchange(m_sounds, 0u);
}

// ---- Commands and options ----

bool Ui::command(const Area& area, std::string_view label, bool enabled, Colour colour) {
    const Item it = item(make_id(label), area, enabled);
    m_painter->text(
        area.inset(theme::kPad, 0.0f), label, kHeadingStyle, text_colour(it, colour), Align::CENTRE
    );
    m_painter->rule(area);

    return it.chosen;
}

bool Ui::action(const Area& area, std::string_view label, bool enabled, Colour colour) {
    const Item it = item(make_id(label), area, enabled);
    m_painter->text(area.inset(theme::kPad, 0.0f), label, kHeadingStyle, text_colour(it, colour));

    return it.chosen;
}

bool Ui::button(const Area& area, std::string_view label, bool enabled) {
    const Item it = item(make_id(label), area, enabled);
    m_painter->text(
        area.inset(theme::kPad, 0.0f),
        label,
        kBodyStyle,
        text_colour(it, theme::kGold),
        Align::CENTRE
    );

    return it.chosen;
}

Area Ui::option_row(const Area& area, std::string_view label, const Item& it, float value) {
    Area line = area.inset(theme::kPad * 0.75f, 0.0f);
    std::string name(label);

    // The game puts a colon after the name of what is set.
    if (!name.empty() && name.back() != ':') {
        name += ':';
    }

    const float room = line.w - theme::kPad;
    const float second = second_width(m_painter->width(name, kBodyStyle), value, room);
    const Area first{line.x, line.y, room - second, line.h};
    const float wide = m_painter->text(first, name, kBodyStyle, text_colour(it, theme::kGold));
    m_painter->rule(area);
    line.cut_left(wide + theme::kPad);

    return line;
}

int Ui::option(const Area& area, std::string_view label, std::string_view value, bool enabled) {
    return option(item(make_id(label), area, enabled), area, label, value);
}

int Ui::option(const Item& it, const Area& area, std::string_view label, std::string_view value) {
    const bool enabled = it.enabled;
    const float wants = m_painter->width(value, kBodyStyle) + 1.0f;
    Area line = option_row(area, label, it, wants + kStepArrows);
    const Colour tone = text_colour(it, theme::kGold);
    int step = 0;

    // The arrows stand beside the value while the row is selected.
    if (it.focused && enabled) {
        const Area right = line.cut_right(9.0f);
        const float wide = std::min(wants, line.w - 11.0f);
        const Area left{line.right() - wide - 11.0f, line.y, 9.0f, line.h};
        m_painter->icon(Icon::LEFT, left, 8.0f, theme::kGold);
        m_painter->icon(Icon::RIGHT, right, 8.0f, theme::kGold);
        line.cut_left(line.w - wide);
        step = take(PRESS_LEFT) ? -1 : take(PRESS_RIGHT) ? 1 : 0;

        // A click on an arrow steps; on the value it opens what the screen has for it.
        if (it.chosen) {
            const float x = m_input.pointer.x;
            const bool by_pointer = m_input.pointer_released;
            step = by_pointer && x >= right.x - 4.0f                             ? 1
                   : by_pointer && x < left.right() + 2.0f && x >= left.x - 6.0f ? -1
                                                                                 : 2;
        }
        if (step == 1 || step == -1) {
            sound(SOUND_MOVE);
        }
    }

    m_painter->text(line, value, kBodyStyle, tone, Align::RIGHT);

    return step;
}

bool Ui::toggle(const Area& area, std::string_view label, bool& on, bool enabled) {
    return toggle(item(make_id(label), area, enabled), area, label, on);
}

bool Ui::toggle(const Item& it, const Area& area, std::string_view label, bool& on) {
    const bool enabled = it.enabled;
    const std::string_view value = say(on ? "Yes" : "No");
    const float wants = m_painter->width(value, kBodyStyle) + 1.0f;
    const Area line = option_row(area, label, it, wants);
    m_painter->text(line, value, kBodyStyle, text_colour(it, theme::kGold), Align::RIGHT);

    const bool stepped = it.focused && enabled && (take(PRESS_LEFT) || take(PRESS_RIGHT));

    if (stepped) {
        sound(SOUND_MOVE);
    }
    if (stepped || it.chosen) {
        on = !on;
        return true;
    }

    return false;
}

bool Ui::slider(
    const Area& area,
    std::string_view label,
    float& share,
    float step,
    std::string_view value,
    bool enabled
) {
    return slider(item(make_id(label), area, enabled), area, label, share, step, value);
}

bool Ui::slider(
    const Item& it,
    const Area& area,
    std::string_view label,
    float& share,
    float step,
    std::string_view value
) {
    const bool enabled = it.enabled;
    Area line = option_row(area, label, it, kTrack + 52.0f);
    m_painter->text(
        line.cut_right(44.0f), value, kSmallStyle, text_colour(it, theme::kMuted), Align::RIGHT
    );
    line.cut_right(8.0f);
    const float wide = std::min(line.w, kTrack);
    const Area track{line.right() - wide, line.middle_y() - 2.0f, wide, 4.0f};
    const float knob = track.x + track.w * std::clamp(share, 0.0f, 1.0f);
    m_painter->fill(track, theme::kField);
    m_painter->fill(
        {track.x, track.y, knob - track.x, track.h}, theme::kGold.faded(enabled ? 0.9f : 0.4f)
    );
    m_painter->dot({knob, track.middle_y()}, 5.0f, text_colour(it, theme::kGold));

    const float before = share;

    // The knob follows the pointer from anywhere on the row's right half.
    if (it.held && enabled && m_pressed_at.x >= track.x - 8.0f) {
        share = std::clamp((m_input.pointer.x - track.x) / track.w, 0.0f, 1.0f);
    } else if (it.focused && enabled && take(PRESS_LEFT)) {
        share = std::clamp(share - step, 0.0f, 1.0f);
    } else if (it.focused && enabled && take(PRESS_RIGHT)) {
        share = std::clamp(share + step, 0.0f, 1.0f);
    }

    return share != before;
}

namespace {

// Around a tab's name and between two tabs, in units.
constexpr float kTabPad = 8.0f;
constexpr float kTabGap = 4.0f;
// The least part of its width a tab keeps to stand beside the others.
constexpr float kNarrowestTab = 0.8f;

// Returns the first tab shown and the one after the last: `current` with as many beside it as
// `room` holds, `wide` being what each takes. The first ones stay as long as `current` fits.
std::pair<int, int> tabs_shown(std::span<const float> wide, int current, float room) {
    const int count = static_cast<int>(wide.size());
    const auto taken = [&wide](int from, int to) {
        return std::accumulate(wide.begin() + from, wide.begin() + to, 0.0f);
    };
    int first = 0;
    int last = std::clamp(current + 1, 0, count);

    while (first + 1 < last && taken(first, last) > room) {
        ++first;
    }
    while (last < count && taken(first, last + 1) <= room) {
        ++last;
    }

    return {first, last};
}

}  // namespace

int Ui::tabs(const Area& area, std::span<const std::string_view> labels, int current) {
    const int count = static_cast<int>(labels.size());
    const float cue = 13.0f;
    Area line = area;
    int next = current;

    // The shoulder buttons' prompts stand at both ends of the row of tabs.
    line.cut_left(prompt({line.x, line.middle_y() - cue * 0.5f}, cue, PRESS_L1) + 8.0f);

    // Long names share the row: every tab gives up the same part of its width.
    std::vector<float> wants;

    for (const std::string_view label : labels) {
        wants.push_back(m_painter->width(label, kHeadingStyle) + 2.0f * kTabPad + kTabGap);
    }

    const float room = line.w - prompt_width(cue, PRESS_R1) - 4.0f;
    const auto [first, last] = tabs_shown(wants, current, room / kNarrowestTab);
    const float total = std::accumulate(wants.begin() + first, wants.begin() + last, 0.0f);
    const float share = std::min(room / total, 1.0f);

    for (int n = first; n < last; ++n) {
        const std::string_view label = labels[static_cast<std::size_t>(n)];
        const Area tab =
            line.cut_left(wants[static_cast<std::size_t>(n)] * share).inset(kTabGap * 0.5f, 0.0f);
        const bool over = m_reading && m_input.has_pointer && tab.contains(m_input.pointer);
        const float lit = glide(make_id(label, 0x7AB), n == current ? 1.0f : 0.0f, theme::kQuick);

        if (lit > 0.01f || over) {
            m_painter
                ->fill(tab.inset(0.0f, 2.0f), theme::kBar.faded(std::max(lit, over ? 0.4f : 0.0f)));
        }

        m_painter->text(
            tab.inset(kTabPad * share, 0.0f),
            label,
            kHeadingStyle,
            mix(theme::kGold, theme::kBright, lit),
            Align::CENTRE
        );

        if (over && m_input.pointer_released && !m_dragged && n != current) {
            next = n;
        }
    }

    prompt({line.x + 4.0f, line.middle_y() - cue * 0.5f}, cue, PRESS_R1);

    if (count > 0 && take(PRESS_L1)) {
        next = (current + count - 1) % count;
    }
    if (count > 0 && take(PRESS_R1)) {
        next = (current + 1) % count;
    }
    if (next != current) {
        sound(SOUND_MOVE);
    }

    return next;
}

// ---- Lists ----

void Ui::scroll(ListState& state, const Area& area, float pitch, float most) {
    const bool over = m_reading && m_input.has_pointer && area.contains(m_input.pointer);
    const float share = most > 0.0f ? area.h / (area.h + most) : 1.0f;
    const float thumb = std::max(area.h * share, kShortestThumb);
    const Area bar{area.right() - 10.0f, area.y, 12.0f, area.h};

    if (over && m_input.wheel != 0.0f) {
        state.target -= m_input.wheel * pitch * 3.0f;
    }

    // The thumb keeps the point it was taken by; a press on the track brings the thumb there.
    if (over && m_input.pointer_pressed && most > 0.0f && bar.contains(m_input.pointer)) {
        const float top = area.y + (area.h - thumb) * (state.scroll / most);
        const float at = m_input.pointer.y - top;
        state.grab = at >= 0.0f && at < thumb ? at : thumb * 0.5f;
        m_pressed = 0;
    } else if (over && m_input.pointer_pressed && m_input.touch) {
        state.panning = true;
        state.pan = m_input.pointer.y;
    }
    if (!m_input.pointer_down) {
        state.grab = -1.0f;
        state.panning = false;
    }

    if (state.grab >= 0.0f && most > 0.0f) {
        state.target = (m_input.pointer.y - state.grab - area.y) / (area.h - thumb) * most;
        state.scroll = std::clamp(state.target, 0.0f, most);
    } else if (state.panning && m_dragged) {
        state.target -= m_input.pointer.y - state.pan;
        state.pan = m_input.pointer.y;
        state.scroll = std::clamp(state.target, 0.0f, most);
    }

    state.target = std::clamp(state.target, 0.0f, most);
}

void Ui::draw_scroll_bar(const ListState& state, const Area& area, float most) {
    const float thumb = std::max(area.h * area.h / (area.h + most), kShortestThumb);
    const float top = area.y + (area.h - thumb) * (state.scroll / most);
    const float x = area.right() - kScrollBar;
    const bool lit = state.grab >= 0.0f;

    m_painter->fill({x, area.y, kScrollBar, area.h}, theme::kLine.faded(0.4f));
    m_painter->fill({x, top, kScrollBar, thumb}, theme::kLineHot.faded(lit ? 1.0f : 0.75f));
}

float Ui::settle_scroll(const ListState& state, Id id) {
    const float seconds = state.grab >= 0.0f || state.panning ? 0.0f : theme::kQuick;

    return glide(make_id("scroll", id), state.target, seconds);
}

namespace {

// Returns the row at or after `from` that takes the selection, looking `way` first and then the
// other way; `from` when every row is a heading.
int selectable_row(const ListSpec& spec, int from, int way) {
    if (!spec.heading) {
        return from;
    }

    for (const int step : {way, -way}) {
        for (int n = from; n >= 0 && n < spec.count; n += step) {
            if (!spec.heading(n)) {
                return n;
            }
        }
    }

    return from;
}

}  // namespace

void Ui::move_list(ListState& state, const ListSpec& spec, int page) {
    const LayerState& layer = m_layers[m_stack.back()];
    const Id here =
        make_id(spec.name, spec.key ? state.key : static_cast<std::uint64_t>(state.cursor));

    // Only while the selection is on one of this list's rows.
    if (!m_reading || editing() || layer.focus != here || spec.count == 0) {
        return;
    }

    // The ends are the first and the last row that can be selected, so an arrow past one leaves.
    const int first = selectable_row(spec, 0, 1);
    const int last = selectable_row(spec, spec.count - 1, -1);
    int to = state.cursor;

    if (state.cursor < last && take(PRESS_DOWN)) {
        ++to;
    } else if (state.cursor > first && take(PRESS_UP)) {
        --to;
    } else if (take(PRESS_PAGE_DOWN) || take(PRESS_R1)) {
        to = std::min(to + page, last);
    } else if (take(PRESS_PAGE_UP) || take(PRESS_L1)) {
        to = std::max(to - page, first);
    } else if (take(PRESS_HOME)) {
        to = first;
    } else if (take(PRESS_END)) {
        to = last;
    }

    to = selectable_row(spec, to, to < state.cursor ? -1 : 1);

    if (to != state.cursor) {
        state.cursor = to;
        state.has_key = false;
        sound(SOUND_MOVE);
    }
}

float Ui::bar_width(const Area& area, int count, float pitch) {
    return static_cast<float>(count) * pitch > area.h + 0.5f ? kScrollBar + 5.0f : 0.0f;
}

ListResult Ui::list(
    const Area& area, const ListSpec& shape, const std::function<void(const ListRow&)>& row
) {
    ListResult out;
    ListSpec spec = shape;

    // Rows that scroll fill the area to its foot, so that none stands there cut in half.
    const float bar = bar_width(area, spec.count, spec.pitch);

    if (bar > 0.0f) {
        spec.pitch = area.h / std::max(std::round(area.h / spec.pitch), 1.0f);
    }

    const Id id = make_id(spec.name, 0x1157);
    const auto key_of = [&spec](int index) {
        return spec.key ? spec.key(index) : static_cast<std::uint64_t>(index);
    };
    ListState& state = m_lists[id];
    state.seen = m_frame;
    state.count = spec.count;

    // An empty list says so and takes no selection.
    if (spec.count == 0) {
        state = {};
        state.seen = m_frame;
        const Area words = area.inset(theme::kPad * 0.5f, 0.0f);
        m_painter->text(words, spec.empty, kBodyStyle, theme::kMuted, Align::CENTRE);
        return out;
    }

    // The selection follows its row when rows came or went.
    state.cursor = std::clamp(state.cursor, 0, spec.count - 1);
    if (state.has_key && key_of(state.cursor) != state.key) {
        for (int n = 0; n < spec.count; ++n) {
            if (key_of(n) == state.key) {
                state.cursor = n;
                break;
            }
        }
    }

    state.cursor = selectable_row(spec, state.cursor, 1);

    LayerState& layer = m_layers[m_stack.back()];
    const Id was = make_id(spec.name, state.has_key ? state.key : key_of(state.cursor));
    const bool had_focus = layer.focus == was;
    const int cursor_before = state.cursor;
    const float most = std::max(0.0f, static_cast<float>(spec.count) * spec.pitch - area.h);
    const int page = std::max(1, static_cast<int>(area.h / spec.pitch) - 1);

    if (state.has_key) {
        move_list(state, spec, page);
    }

    const bool moved = !state.has_key || state.cursor != cursor_before;
    state.key = key_of(state.cursor);

    // A move by the pad takes the selection along and scrolls its row into view.
    if (moved) {
        if (had_focus) {
            layer.focus = make_id(spec.name, state.key);
        }

        const float top = static_cast<float>(state.cursor) * spec.pitch;
        state.target = std::clamp(state.target, top + spec.pitch - area.h, top);

        // The headings over the first row come into view with it.
        if (state.cursor == selectable_row(spec, 0, 1)) {
            state.target = 0.0f;
        }

        state.has_key = true;
    }

    scroll(state, area, spec.pitch, most);
    state.scroll = settle_scroll(state, id);

    const bool has_bar = most > 0.0f;
    const float beside = spec.steady ? kScrollBar + 5.0f : bar;
    const Area rows{area.x, area.y, area.w - beside, area.h};
    const int first = std::max(0, static_cast<int>(state.scroll / spec.pitch));
    const int past =
        std::min(spec.count, static_cast<int>((state.scroll + area.h) / spec.pitch) + 1);
    m_painter->clip(area);

    for (int n = first; n < past; ++n) {
        const Area whole{
            rows.x, rows.y + static_cast<float>(n) * spec.pitch - state.scroll, rows.w, spec.pitch
        };
        const Area seen = intersect(whole, rows);
        const Id row_id = make_id(spec.name, key_of(n));
        ListRow each{n, whole, {}};

        if (!spec.heading || !spec.heading(n)) {
            each.item = item(row_id, seen, true, false);
            layer.entries.back().list = id;
        }

        if (each.item.focused) {
            draw_bar(whole, true);
            // The pointer or Tab may have brought the selection here.
            state.cursor = n;
            state.key = key_of(n);
            out.focused = true;
        }
        if (each.item.chosen) {
            out.chosen = n;
        }
        if (spec.lines) {
            m_painter->rule(whole);
        }

        row(each);
    }

    m_painter->unclip();

    // A selected row that is scrolling into view is still the selection.
    if (state.cursor < first || state.cursor >= past) {
        layer.entries.push_back(
            {make_id(spec.name, state.key),
             {rows.x, state.cursor < first ? rows.y : rows.bottom(), rows.w, 0.0f},
             true,
             id}
        );
        out.focused = out.focused || layer.focus == make_id(spec.name, state.key);
    }

    if (has_bar) {
        draw_scroll_bar(state, area, most);
    }

    out.cursor = state.cursor;

    return out;
}

float Ui::reading_width(float width) {
    return width - kScrollBar - 9.0f;
}

bool Ui::reading(
    const Area& area,
    std::string_view name,
    int count,
    float pitch,
    const std::function<void(int, const Area&)>& row
) {
    const Id id = make_id(name, 0x7EAD);
    const float most = std::max(0.0f, static_cast<float>(count) * pitch - area.h);
    ListState& state = m_lists[id];

    // A text that was away starts at its first line again.
    if (state.seen + 1 != m_frame) {
        state = {};
        m_motions.erase(make_id("scroll", id));
    }

    state.seen = m_frame;

    if (most > 0.0f) {
        const float page = area.h - pitch;

        if (take(PRESS_DOWN)) {
            state.target += pitch * 2.0f;
        }

        if (take(PRESS_UP)) {
            state.target -= pitch * 2.0f;
        }

        if (take(PRESS_PAGE_DOWN) || take(PRESS_R1)) {
            state.target += page;
        }

        if (take(PRESS_PAGE_UP) || take(PRESS_L1)) {
            state.target -= page;
        }

        if (take(PRESS_HOME)) {
            state.target = 0.0f;
        }

        if (take(PRESS_END)) {
            state.target = most;
        }
    }

    scroll(state, area, pitch, most);
    state.scroll = std::clamp(settle_scroll(state, id), 0.0f, most);
    m_painter->clip(area);

    for (int n = 0; n < count; ++n) {
        const Area line{
            area.x,
            area.y + static_cast<float>(n) * pitch - state.scroll,
            reading_width(area.w),
            pitch
        };

        if (line.bottom() > area.y && line.y < area.bottom()) {
            row(n, line);
        }
    }

    m_painter->unclip();

    if (most > 0.0f) {
        draw_scroll_bar(state, area, most);
    }

    return most > 0.0f;
}

void Ui::list_select(std::string_view name, int index) {
    ListState& state = m_lists[make_id(name, 0x1157)];
    state.cursor = std::max(index, 0);
    state.has_key = false;
    state.seen = m_frame;
}

// ---- Text ----

void Ui::edit(std::string_view name) {
    m_edit = {};
    m_edit.id = make_id(name);
    m_edit.keys = m_input.device == Device::PLAYSTATION || m_input.device == Device::XBOX;
    m_edit.caret = m_edit.anchor = std::string::npos;
    m_edit.seen = m_frame;
}

void Ui::stop_editing() {
    m_edit = {};
}

bool Ui::type(std::string& text, int most) {
    const std::uint32_t edits = m_input.edits | std::exchange(m_edit.pending_edits, 0u);
    TextEdit edit{text, m_edit.caret, m_edit.anchor, most};
    edit.clamp();
    edit.apply(edits, m_input.extend);
    edit.insert(m_input.typed);
    edit.insert(std::exchange(m_edit.pending, {}));
    m_edit.caret = edit.caret;
    m_edit.anchor = edit.anchor;

    return (edits & EDIT_ENTER) != 0;
}

bool Ui::text_field(
    const Area& area,
    std::string_view name,
    std::string& text,
    std::string_view placeholder,
    int most,
    bool secret
) {
    const Id id = make_id(name);
    const Item it = item(id, area, true, false);
    const bool was_editing = m_edit.id == id;
    bool done = false;

    // Choosing the field starts typing, and so does typing while it is selected.
    if (it.chosen || (it.focused && !editing() && !m_input.typed.empty())) {
        if (!was_editing) {
            edit(name);
        }
    }

    const bool on = m_edit.id == id;

    if (on) {
        m_edit.seen = m_frame;
        const bool escape = (m_input.edits & EDIT_ESCAPE) != 0;
        done = type(text, most);

        // Escape leaves the text as it stands.
        if (escape) {
            stop_editing();
            sound(SOUND_BACK);
            done = false;
        }
        if (done) {
            m_edit.caret = m_edit.anchor = text.size();
            sound(SOUND_SELECT);
        }
    }

    m_painter->fill(area, theme::kField);
    m_painter->outline(area, on ? theme::kLineHot : theme::kLine.faded(it.focused ? 1.8f : 1.0f));
    const Area line = area.inset(theme::kPad, 0.0f);
    const std::string shown = secret ? std::string(count_characters(text), '*') : text;

    if (m_edit.id == id) {
        m_edit.shown = shown;
    }
    if (shown.empty() && !on) {
        m_painter->text(line, placeholder, kBodyStyle, theme::kMuted.faded(0.8f));
        return done;
    }
    if (!on || m_edit.id != id) {
        m_painter->text(line, shown, kBodyStyle, theme::kGold);
        return done;
    }

    // While typing, the line scrolls so the caret stays in the field.
    const auto place = [&](std::size_t byte) {
        const std::size_t end =
            secret ? count_characters(std::string_view(text).substr(0, byte)) : byte;
        return m_painter->width(std::string_view(shown).substr(0, end), kBodyStyle);
    };
    const float caret = place(m_edit.caret);
    const float anchor = place(m_edit.anchor);
    const float shift = std::max(0.0f, caret - line.w + 2.0f);
    m_painter->clip(area.inset(theme::kPad - 1.0f, 0.0f));

    if (m_edit.caret != m_edit.anchor) {
        const float left = std::min(caret, anchor);
        m_painter->fill(
            {line.x + left - shift, area.y + 3.0f, std::abs(caret - anchor), area.h - 6.0f},
            theme::kBar
        );
    }

    const Area run{line.x - shift, line.y, 4000.0f, line.h};
    m_painter->text(run, shown, kBodyStyle, theme::kBright);

    if (std::fmod(m_time, 1.0) < 0.6) {
        m_painter->fill(
            {line.x + caret - shift + 0.5f, area.y + 4.0f, 1.3f, area.h - 8.0f}, theme::kBright
        );
    }

    m_painter->unclip();

    return done;
}

void Ui::draw_keys() {
    if (m_edit.id == 0 || !m_edit.keys) {
        return;
    }

    // Ten keys a row; the second page has the signs.
    static constexpr std::string_view kPages[2][4] = {
        {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?"},
        {"!@#$%^&*()", "-_=+[]{}\\|", ";:\"/<>~`'!", "+-*/=,.:?!"},
    };
    constexpr float kKey = 27.0f;
    constexpr float kKeyGap = 3.0f;
    constexpr float kPitch = kKey + kKeyGap;
    begin_layer("on-screen keys", true);
    const Area whole = m_painter->picture();
    constexpr float kLine = 26.0f;
    Area box{
        whole.middle_x() - kPitch * 5.0f - 12.0f,
        188.0f,
        kPitch * 10.0f + 24.0f - kKeyGap,
        kPitch * 5.0f + 24.0f + kLine
    };
    m_painter->fill(box, theme::kPopup);
    m_painter->outline(box, theme::kLine);
    box = box.inset(12.0f, 12.0f);

    // What is being written, over the keys: they may cover the field itself.
    const Area written = box.cut_top(kLine - 4.0f);
    box.cut_top(4.0f);
    m_painter->fill(written, theme::kField);
    m_painter->outline(written, theme::kLine);
    const float wide =
        std::max(0.0f, m_painter->width(m_edit.shown, kBodyStyle) - written.w + 16.0f);
    m_painter->clip(written.inset(4.0f, 0.0f));
    const float end = m_painter->text(
        {written.x + 6.0f - wide, written.y, 4000.0f, written.h},
        m_edit.shown,
        kBodyStyle,
        theme::kBright
    );
    m_painter->fill(
        {written.x + 7.0f - wide + end, written.y + 4.0f, 1.3f, written.h - 8.0f}, theme::kBright
    );
    m_painter->unclip();

    for (int line = 0; line < 4; ++line) {
        const std::string_view keys = kPages[m_edit.page][line];
        Area strip = box.cut_top(kKey);
        box.cut_top(kKeyGap);

        for (const char key : keys) {
            const Area cap = strip.cut_left(kKey);
            strip.cut_left(kKeyGap);
            const bool letter = key >= 'a' && key <= 'z';
            const char shown = letter && m_edit.capitals ? static_cast<char>(key - 'a' + 'A') : key;
            const Item it = item(make_id("key", static_cast<std::uint64_t>(line * 256 + key)), cap);
            m_painter->outline(cap, theme::kLine);
            m_painter->text(
                cap,
                std::string_view(&shown, 1),
                kBodyStyle,
                text_colour(it, theme::kGold),
                Align::CENTRE
            );

            if (it.chosen) {
                m_edit.pending += shown;
                m_edit.capitals = false;
            }
        }
    }

    // The last row: shift, signs, space, erase, done.
    Area strip = box.cut_top(kKey);
    const auto wide_key =
        [&](std::string_view name, float keys, Icon icon, std::string_view label) {
            const Area cap = strip.cut_left(keys * kPitch - kKeyGap);
            strip.cut_left(kKeyGap);
            const Item it = item(make_id(name), cap);
            const Colour tone = text_colour(it, theme::kGold);
            m_painter->outline(cap, theme::kLine);

            if (icon != Icon::NONE) {
                m_painter->icon(icon, cap, 14.0f, tone);
            } else {
                m_painter->text(cap, label, kSmallStyle, tone, Align::CENTRE);
            }

            return it.chosen;
        };
    focus_first(make_id("key", static_cast<std::uint64_t>(256 + 'q')));

    if (wide_key("key shift", 1.5f, Icon::SHIFT, "") || take(PRESS_L1)) {
        m_edit.capitals = !m_edit.capitals;
    }
    if (wide_key("key signs", 1.5f, Icon::NONE, m_edit.page == 0 ? "!?#" : "abc")
        || take(PRESS_R1)) {
        m_edit.page = 1 - m_edit.page;
    }
    if (wide_key("key space", 3.5f, Icon::NONE, say("Space")) || take(PRESS_CIRCLE)) {
        m_edit.pending += ' ';
    }
    if (wide_key("key erase", 1.5f, Icon::BACKSPACE, "") || take(PRESS_SQUARE)) {
        m_edit.pending_edits |= EDIT_BACKSPACE;
        sound(SOUND_MOVE);
    }
    if (wide_key("key done", 2.0f, Icon::NONE, say("Done")) || take(PRESS_START)) {
        m_edit.pending_edits |= EDIT_ENTER;
    }

    std::vector<Hint> commands{
        {PRESS_ACCEPT, say("TYPE")}, {PRESS_SQUARE, say("ERASE")}, {PRESS_BACK, say("CLOSE")}
    };

    // At 4:3, less wide than this, the plate has no room for all: the keys have a space bar too.
    constexpr float kWideFrom = 700.0f;

    if (whole.w > kWideFrom) {
        commands.push_back({PRESS_CIRCLE, say("SPACE")});
    }

    commands.push_back({PRESS_START, say("DONE")});
    hints(std::move(commands));
    const bool closed = take(PRESS_BACK);

    // The arrows belong to the keys while they are up, not to the field.
    LayerState& layer = m_layers[m_stack.back()];

    if (m_reading) {
        navigate(layer, m_presses);
    }

    end_layer();

    if (closed) {
        sound(SOUND_BACK);
        stop_editing();
    }
}

// ---- The bar of commands ----

void Ui::hints(std::vector<Hint> hints) {
    m_hints = std::move(hints);
}

namespace {

// What a press is called on a pad. The keyboard's names are in keys.h.
struct PromptName {
    std::uint32_t press;
    const char* playstation;
    const char* xbox;
};

constexpr PromptName kPromptNames[] = {
    {PRESS_ACCEPT, "", "A"},
    {PRESS_BACK, "", "Y"},
    {PRESS_SQUARE, "", "X"},
    {PRESS_CIRCLE, "", "B"},
    {PRESS_L1, "L1", "LB"},
    {PRESS_R1, "R1", "RB"},
    {PRESS_L2, "L2", "LT"},
    {PRESS_R2, "R2", "RT"},
    {PRESS_START, "START", "MENU"},
    {PRESS_SELECT, "SELECT", "VIEW"},
    {PRESS_CHAT, "SELECT", "VIEW"},
};

// Returns the name of `press` on `device`, or "" for one drawn as a shape.
std::string_view prompt_name(std::uint32_t press, Device device) {
    if (device == Device::KEYBOARD) {
        return say(key_name(press));
    }

    for (const PromptName& name : kPromptNames) {
        if (name.press == press) {
            return device == Device::XBOX ? name.xbox : name.playstation;
        }
    }

    return "?";
}

// Returns whether `press` is one of the pad's four round buttons.
bool is_round(std::uint32_t press) {
    return (press & (PRESS_ACCEPT | PRESS_BACK | PRESS_SQUARE | PRESS_CIRCLE)) != 0;
}

}  // namespace

float Ui::prompt_width(float height, std::uint32_t press) const {
    // A finger presses the command itself.
    if (m_input.device == Device::TOUCH) {
        return 0.0f;
    }
    if (m_input.device != Device::KEYBOARD && is_round(press)) {
        return height;
    }

    const TextStyle style{Font::PLAIN, height * 0.86f};

    return std::max(
        m_painter->width(prompt_name(press, m_input.device), style) + height * 0.6f, height
    );
}

float Ui::prompt(Point at, float height, std::uint32_t press, float alpha) {
    const float wide = prompt_width(height, press);

    if (wide <= 0.0f) {
        return 0.0f;
    }

    const Area area{at.x, at.y, wide, height};
    constexpr Colour kDisc{34, 28, 32, 0.92f};
    constexpr Colour kRim{150, 140, 136, 0.8f};
    constexpr Colour kCap{58, 50, 50, 0.95f};

    if (m_input.device != Device::KEYBOARD && is_round(press)) {
        const Point centre{area.middle_x(), area.middle_y()};
        const float radius = height * 0.5f;
        m_painter->dot(centre, radius, kRim.faded(alpha));
        m_painter->dot(centre, radius - 0.9f, kDisc.with_alpha(alpha));

        struct Face {
            std::uint32_t press;
            Icon icon;
            Colour shape;
            Colour letter;
        };

        constexpr Face kFaces[] = {
            {PRESS_ACCEPT, Icon::CROSS_BUTTON, {124, 178, 240, 1.0f}, {122, 206, 96, 1.0f}},
            {PRESS_BACK, Icon::TRIANGLE_BUTTON, {72, 214, 172, 1.0f}, {246, 204, 72, 1.0f}},
            {PRESS_SQUARE, Icon::SQUARE_BUTTON, {232, 150, 212, 1.0f}, {104, 164, 246, 1.0f}},
            {PRESS_CIRCLE, Icon::CIRCLE_BUTTON, {246, 104, 116, 1.0f}, {240, 96, 84, 1.0f}},
        };

        for (const Face& face : kFaces) {
            if (face.press != press) {
                continue;
            }
            if (m_input.device == Device::XBOX) {
                m_painter->text(
                    area,
                    prompt_name(press, Device::XBOX),
                    {Font::PLAIN, height * 0.95f},
                    face.letter.faded(alpha),
                    Align::CENTRE
                );
            } else {
                m_painter->icon(face.icon, area, height * 0.78f, face.shape.faded(alpha));
            }
        }

        return wide;
    }

    m_painter
        ->panel(area, kCap.with_alpha(alpha * 0.95f), kRim.faded(alpha), CUT_ALL, height * 0.18f);
    m_painter->text(
        area,
        prompt_name(press, m_input.device),
        {Font::PLAIN, height * 0.86f},
        theme::kBright.faded(alpha),
        Align::CENTRE
    );

    return wide;
}

bool Ui::draw_hints(const Area& left, const Area& middle, const Area& right) {
    constexpr float kButton = 15.0f;
    const auto draw = [this](const Hint& hint, const Area& area, float size) {
        const float cue = prompt_width(kButton, hint.press);
        const float gap = cue > 0.0f ? 5.0f : 0.0f;
        const float room = area.w - cue - gap - 6.0f;
        TextStyle style = kHeadingStyle;
        style.size *= size;
        const float wide = std::min(m_painter->width(hint.label, style), room);

        const float alpha = hint.enabled ? 1.0f : 0.45f;
        const bool over = hint.enabled && m_input.has_pointer && area.contains(m_input.pointer);
        Area line{
            area.middle_x() - (cue + gap + wide) * 0.5f, area.y, cue + gap + wide + 1.0f, area.h
        };

        if (over) {
            m_painter->fill(area.inset(2.0f, 2.0f), theme::kBarHover);
        }

        prompt({line.x, line.middle_y() - kButton * 0.5f}, kButton, hint.press, alpha);
        line.cut_left(cue + gap);
        m_painter
            ->text(line, hint.label, style, (over ? theme::kBright : theme::kGold).faded(alpha));

        if (over && m_input.pointer_released && !m_dragged && area.contains(m_pressed_at)) {
            m_injected |= hint.press;
        }
    };

    // How much of its size a command keeps on a plate of `room`, at least four fifths.
    const auto fit = [this](const Hint& hint, float room) {
        const float cue = prompt_width(kButton, hint.press);
        const float wide = m_painter->width(hint.label, kHeadingStyle);
        room -= cue + (cue > 0.0f ? 5.0f : 0.0f) + 6.0f;

        return wide > room ? std::max(room / wide, 0.8f) : 1.0f;
    };

    std::vector<const Hint*> others;

    for (const Hint& hint : m_hints) {
        if (hint.press == PRESS_ACCEPT) {
            draw(hint, left, fit(hint, left.w));
        } else if (hint.press == PRESS_BACK) {
            draw(hint, right, fit(hint, right.w));
        } else {
            others.push_back(&hint);
        }
    }

    // The others share the plate between the two. A button keeps its size, so where they need more
    // than there is, only the labels give way, each the same part.
    float labels = 0.0f;
    float buttons = 0.0f;
    const auto label = [this](const Hint& hint) {
        return m_painter->width(hint.label, kHeadingStyle);
    };
    const auto button = [this](const Hint& hint) {
        return prompt_width(kButton, hint.press) + 12.0f;
    };

    for (const Hint* hint : others) {
        labels += label(*hint);
        buttons += button(*hint);
    }

    const float room = middle.w - buttons;
    const float share = labels > room ? room / labels : 1.0f;
    // What is left over goes between them.
    const float apart =
        others.empty() ? 0.0f : (room - labels * share) / static_cast<float>(others.size());
    Area line = middle;
    float size = 1.0f;

    // They print at one size, the smallest any of them needs.
    for (const Hint* hint : others) {
        size = std::min(size, fit(*hint, button(*hint) + label(*hint) * share + apart));
    }
    for (const Hint* hint : others) {
        draw(*hint, line.cut_left(button(*hint) + label(*hint) * share + apart), size);
    }

    return !others.empty();
}

// ---- Small drawings ----

void Ui::ping(const Area& area, int ms) {
    Area line = area;
    char number[12];

    // An unknown round trip is a dash with no bars.
    if (ms < 0) {
        m_painter->text(line, "-", kSmallStyle, theme::kMuted, Align::RIGHT);
        return;
    }

    std::snprintf(number, sizeof number, "%d", std::min(ms, 999));
    m_painter->text(line.cut_right(26.0f), number, kSmallStyle, theme::kMuted, Align::RIGHT);
    line.cut_right(2.0f);

    const int bars = ms <= 60 ? 4 : ms <= 110 ? 3 : ms <= 180 ? 2 : 1;
    const Colour tone = bars >= 3 ? theme::kFriend : bars == 2 ? theme::kWarning : theme::kDanger;
    const float bottom = line.middle_y() + 5.0f;

    for (int n = 0; n < 4; ++n) {
        const float high = 3.0f + static_cast<float>(n) * 2.4f;
        m_painter->fill(
            {line.right() - 13.0f + static_cast<float>(n) * 3.3f, bottom - high, 2.2f, high},
            n < bars ? tone : theme::kMuted.with_alpha(0.28f)
        );
    }
}

float Ui::chip(Point at, std::string_view label, Colour colour, Icon icon) {
    const float gap = icon != Icon::NONE ? 13.0f : 0.0f;
    const TextStyle style{Font::PLAIN, 12.5f};
    const float wide = m_painter->width(label, style) + gap + 3.0f;
    Area box{at.x, at.y, wide, 15.0f};

    if (icon != Icon::NONE) {
        m_painter->icon(icon, box.cut_left(10.0f), 10.0f, colour);
        box.cut_left(gap - 10.0f);
    }

    m_painter->text(box, label, style, colour);

    return wide;
}

}  // namespace openrac::mpui::front
