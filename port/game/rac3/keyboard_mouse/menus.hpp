// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's menus under the mouse, apart from the game so they are tested alone. A list is
// known by what the game drew: its selected row has a bar behind it, and the other rows are texts
// lined up with the bar's own. The mouse only presses the d-pad and the buttons: a step, a look at
// where the bar went, then the next step, so rows the game skips and lists that scroll cost nothing
// but the way. The same reads serve single player and a match (game/rac3-pal/host/menu_texts.c).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "game/common/keyboard_mouse/kbm.hpp"

namespace kbm3 {

// A box on the game's 2D screen: left, top, right, bottom.
struct Box {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;

    // Returns its width.
    [[nodiscard]] float width() const { return x1 - x0; }

    // Returns its height.
    [[nodiscard]] float height() const { return y1 - y0; }

    // Returns its middle across.
    [[nodiscard]] float cx() const { return (x0 + x1) * 0.5f; }

    // Returns its middle down.
    [[nodiscard]] float cy() const { return (y0 + y1) * 0.5f; }

    // Whether the point is in it, with a margin round it.
    [[nodiscard]] bool contains(float px, float py, float margin = 0.0f) const {
        return px >= x0 - margin && px <= x1 + margin && py >= y0 - margin && py <= y1 + margin;
    }
};

// A text the game drew, and whether a button icon is in it.
struct MenuText {
    Box box;
    bool icon = false;
};

// A button icon the game drew: the pad's button and the box of it and the words after it.
struct MenuIcon {
    std::uint16_t button = 0;
    Box box;
};

// What the menus drew last.
struct MenuFrame {
    std::vector<MenuText> texts;
    std::vector<MenuIcon> icons;
    std::vector<Box> boxes;  // the untextured ones: bars, tracks, panels, lines
};

// The heights a selected row's bar has, and the least width (seen: 20 to 40 by 220 to 420).
inline constexpr float kBarMinHeight = 12.0f;
inline constexpr float kBarMaxHeight = 60.0f;
inline constexpr float kBarMinWidth = 60.0f;
// How far apart, in pixels, two things lined up may be.
inline constexpr float kAligned = 4.0f;
// How much higher than another a row's text may be (letters differ).
inline constexpr float kTextHeights = 4.0f;
// The pointer's margin round a button icon and its words.
inline constexpr float kIconMargin = 4.0f;

// The button of a button icon's glyph code in the game's texts: Cross 0x10, Circle, Triangle,
// Square, L1, R1, L2, R2 0x17; 0 for the sticks and anything else.
inline std::uint16_t button_of_code(int code) {
    switch (code) {
        case 0x10:
            return kbm::kCross;
        case 0x11:
            return kbm::kCircle;
        case 0x12:
            return kbm::kTriangle;
        case 0x13:
            return kbm::kSquare;
        case 0x14:
            return kbm::kL1;
        case 0x15:
            return kbm::kR1;
        case 0x16:
            return kbm::kL2;
        case 0x17:
            return kbm::kR2;
        default:
            return 0;
    }
}

// The bar behind the selected row: the box of a row's size with texts of one line in it, and no
// button icon. Null when no list is up.
inline const Box* selected_bar(const MenuFrame& f) {
    const Box* bar = nullptr;

    // The last one drawn wins: it is over the others.
    for (const Box& b : f.boxes) {
        // Only a box of a row's size.
        if (b.height() < kBarMinHeight || b.height() > kBarMaxHeight || b.width() < kBarMinWidth) {
            continue;
        }

        bool row = false;
        bool other = false;

        // Its texts: in its middle and as high as it at most.
        for (const MenuText& t : f.texts) {
            // Not in this box.
            if (!b.contains(t.box.cx(), t.box.cy())) {
                continue;
            }

            const bool middle = std::abs(t.box.cy() - b.cy()) <= kAligned;

            row = row || (middle && !t.icon);
            other = other || t.icon || !middle;
        }

        // A row's text alone in it.
        if (row && !other) {
            bar = &b;
        }
    }

    return bar;
}

// Whether `a` and `b` stand in one column: their left sides, middles or right sides line up.
inline bool in_column(const Box& a, const Box& b) {
    return std::abs(a.x0 - b.x0) <= kAligned || std::abs(a.cx() - b.cx()) <= kAligned
           || std::abs(a.x1 - b.x1) <= kAligned;
}

// The panel round `bar`: the smallest box higher than a row that holds it, null when the game drew
// none.
inline const Box* panel_of(const MenuFrame& f, const Box& bar) {
    const Box* panel = nullptr;

    // The smallest box that holds the bar whole.
    for (const Box& b : f.boxes) {
        const bool holds = b.x0 <= bar.x0 && b.x1 >= bar.x1 && b.y0 <= bar.y0 && b.y1 >= bar.y1;

        // Higher than any row, and smaller than the best so far.
        if (holds && b.height() > kBarMaxHeight
            && (panel == nullptr || b.height() < panel->height())) {
            panel = &b;
        }
    }

    return panel;
}

// Whether the text `t` is a row of the list whose selected row has `bar` behind it: lined up with a
// text on the bar, as high as it, and in the bar's panel.
inline bool is_row(const MenuFrame& f, const Box& bar, const MenuText& t) {
    const Box* panel = panel_of(f, bar);

    // A button's hint, a title over the panel, or a text beside the list.
    if (t.icon || t.box.cx() < bar.x0 || t.box.cx() > bar.x1
        || (panel != nullptr && !panel->contains(t.box.cx(), t.box.cy()))) {
        return false;
    }

    // Lined up with one of the selected row's texts.
    return std::any_of(f.texts.begin(), f.texts.end(), [&](const MenuText& own) {
        return bar.contains(own.box.cx(), own.box.cy()) && in_column(own.box, t.box)
               && std::abs(own.box.height() - t.box.height()) <= kTextHeights;
    });
}

// The row of a list under the pointer.
struct RowHit {
    bool list = false;      // a list is up
    bool hit = false;       // the pointer is on one of its rows
    bool selected = false;  // the selected one
    float y = 0.0f;         // the row's middle
    Box bar;                // the bar behind the selected row
};

// Finds the row the pointer at (`px`, `py`) is on: anywhere across the list, as high as the bar.
inline RowHit row_at(const MenuFrame& f, float px, float py) {
    RowHit r;
    const Box* bar = selected_bar(f);

    // No list up.
    if (bar == nullptr) {
        return r;
    }

    r.list = true;
    r.bar = *bar;

    // Beside the list.
    if (px < bar->x0 || px > bar->x1) {
        return r;
    }

    // On the selected row.
    if (py >= bar->y0 && py <= bar->y1) {
        r.hit = r.selected = true;
        r.y = bar->cy();
        return r;
    }

    float nearest = bar->height() * 0.5f;

    // The nearest other row within half a bar.
    for (const MenuText& t : f.texts) {
        const float away = std::abs(t.box.cy() - py);

        if (away <= nearest && !bar->contains(t.box.cx(), t.box.cy()) && is_row(f, *bar, t)) {
            nearest = away;
            r.hit = true;
            r.y = t.box.cy();
        }
    }

    return r;
}

// The slider on the selected row: its track (a thin wide box) and its knob (small boxes over it).
struct Slider {
    bool there = false;
    Box track;
    float knob = 0.0f;  // the knob's middle across
};

// Returns the slider on the row with `bar` behind it.
inline Slider slider_on(const MenuFrame& f, const Box& bar) {
    Slider s;

    // The track: thin, wide and in the bar's middle.
    for (const Box& b : f.boxes) {
        if (b.height() >= 4.0f && b.height() <= 12.0f && b.width() >= kBarMinWidth && b.x0 >= bar.x0
            && b.x1 <= bar.x1 && std::abs(b.cy() - bar.cy()) <= kAligned) {
            s.track = b;
        }
    }

    // No slider on this row.
    if (s.track.width() <= 0.0f) {
        return s;
    }

    float left = s.track.x1;
    float right = s.track.x0;

    // The knob: the narrow boxes that stand out over the track.
    for (const Box& b : f.boxes) {
        const bool narrow = b.width() >= 4.0f && b.width() <= 24.0f;
        const bool over = b.y0 < s.track.y0 && b.y1 > bar.y0 && b.y0 >= bar.y0 - bar.height();

        if (narrow && over && b.x0 >= s.track.x0 - 8.0f && b.x1 <= s.track.x1 + 8.0f) {
            left = std::min(left, b.x0);
            right = std::max(right, b.x1);
        }
    }

    s.there = right > left;
    s.knob = (left + right) * 0.5f;

    return s;
}

// A row the selection is on its way to: one step, a look at the bar, the next.
class ListSeek {
public:
    // Goes to the row with its middle at `y`; `confirm` presses Cross there.
    void start(float y, bool confirm) {
        active_ = true;
        confirm_ = confirm;
        target_ = y;
        wait_ = 0;
        pressed_ = false;
        steps_ = kMaxSteps;
    }

    // Stops where the selection is.
    void stop() { active_ = false; }

    // Whether it is on its way.
    [[nodiscard]] bool active() const { return active_; }

    // Whether it goes to the row at `y`.
    [[nodiscard]] bool to(float y) const { return active_ && std::abs(target_ - y) <= kAligned; }

    // Presses Cross at the end of a way that was only a hover's.
    void confirm() { confirm_ = true; }

    // The button to press this tick, 0 for none: `bar` the selected row's bar now (null when none
    // was drawn), `idle` whether the last press is over.
    std::uint16_t update(const Box* bar, bool idle) {
        // Not on its way.
        if (!active_) {
            return 0;
        }

        const float y = bar != nullptr ? bar->cy() : 0.0f;
        const bool still = bar != nullptr && std::abs(y - seen_) <= 0.5f;

        seen_ = y;
        ++wait_;

        // The menu went away, or does not answer: give up, and press nothing.
        if (wait_ > kAnswerTicks) {
            active_ = false;
            return 0;
        }

        // The last press runs, the bar moves, or it has not answered the press yet.
        if (!idle || !still || (pressed_ && std::abs(y - from_) <= kAligned)) {
            return 0;
        }

        // There: Cross for a click.
        if (std::abs(y - target_) <= kAligned) {
            active_ = false;
            return confirm_ ? kbm::kCross : std::uint16_t{0};
        }

        const std::uint16_t step = target_ < y ? kbm::kUp : kbm::kDown;

        // Past it (a row the game skips) or round the list's end: give up here.
        if ((pressed_ && step != step_) || steps_-- <= 0) {
            active_ = false;
            return 0;
        }

        step_ = step;
        from_ = y;
        pressed_ = true;
        wait_ = 0;

        return step;
    }

private:
    // The ticks the bar gets to answer a step.
    static constexpr int kAnswerTicks = 20;
    // The most steps of one way (assumed: no list shows more rows at once).
    static constexpr int kMaxSteps = 32;

    bool active_ = false;
    bool confirm_ = false;
    bool pressed_ = false;    // a step was pressed on this way
    std::uint16_t step_ = 0;  // the last step
    float target_ = 0.0f;     // the row's middle
    float from_ = 0.0f;       // where the bar was at the last step
    float seen_ = -1.0f;      // where the bar was at the last tick
    int wait_ = 0;            // ticks since the last step
    int steps_ = 0;           // steps left
};

// Whether a question is up over a page: a button named twice at two places, the page's and the
// question's own ("Back" and "No"). The page's rows do not count then.
inline bool popup_up(const MenuFrame& f) {
    // Each icon against those before it.
    for (std::size_t i = 1; i < f.icons.size(); ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            const bool apart = std::abs(f.icons[i].box.x0 - f.icons[j].box.x0) > kIconMargin
                               || std::abs(f.icons[i].box.y0 - f.icons[j].box.y0) > kIconMargin;

            if (f.icons[i].button == f.icons[j].button && f.icons[i].button != 0 && apart) {
                return true;
            }
        }
    }

    return false;
}

// The button of the icon under the pointer at (`px`, `py`), 0 for none.
inline std::uint16_t icon_at(const MenuFrame& f, float px, float py) {
    // The first icon whose words hold the point.
    for (const MenuIcon& i : f.icons) {
        if (i.button != 0 && i.box.contains(px, py, kIconMargin)) {
            return i.button;
        }
    }

    return 0;
}

// Whether a click beside every item may press Cross, as the button does: never while a list is up
// (`list`); where the game names buttons, only when Cross is one of them, and in a `dialog` the
// only one (else it could answer yes).
inline bool click_is_cross(const MenuFrame& f, bool list, bool dialog) {
    // Beside a list's rows.
    if (list) {
        return false;
    }

    bool cross = false;
    bool other = false;

    // The buttons named.
    for (const MenuIcon& i : f.icons) {
        cross = cross || i.button == kbm::kCross;
        other = other || (i.button != 0 && i.button != kbm::kCross);
    }

    // None named: a picture, a "press any button".
    if (!cross && !other) {
        return true;
    }

    return cross && !(dialog && other);
}

}  // namespace kbm3
