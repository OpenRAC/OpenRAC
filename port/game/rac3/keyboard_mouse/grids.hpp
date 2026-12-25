// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's menus of pictures under the mouse (game/rac3-pal/host/menu_grids.h), apart from
// the game so they are tested alone. The mouse only presses the pad: the way to the item under the
// pointer is found among the game's own steps, and each step waits for the last one's answer.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "game/common/keyboard_mouse/kbm.hpp"
#include "game/rac3-pal/host/menu_grids.h"

namespace kbm3 {

using Grid = openrac_rac3_menu_grid;

// The Quick Select page's weapons: 5 across, then its gadgets: 4 across.
inline constexpr int kQuickWeapons = 20;

// Returns `value` moved by `step` and wrapped within `count`.
inline int wrapped(int value, int step, int count) {
    return (value + step + count) % count;
}

// The weapons page after a step by (`dx`, `dy`) from `cell`: both ways wrap.
inline int weapons_step(int cell, int dx, int dy) {
    return wrapped(cell / 10, dy, 2) * 10 + wrapped(cell % 10, dx, 10);
}

// The gadgets page's: five over four, both ways wrap, and the fifth goes to the fourth below.
inline int gadgets_step(int cell, int dx, int dy) {
    // Up and down change the row.
    if (dy != 0) {
        return cell >= 5 ? cell - 5 : cell == 4 ? 8 : cell + 5;
    }

    return cell >= 5 ? 5 + wrapped(cell - 5, dx, 4) : wrapped(cell, dx, 5);
}

// The items page's: both ways wrap.
inline int items_step(int cell, int dx, int dy) {
    return wrapped(cell / 5, dy, 2) * 5 + wrapped(cell % 5, dx, 5);
}

// The Quick Select page's: past the sides of the weapons' lower two rows are the gadgets' two.
inline int quick_step(int cell, int dx, int dy) {
    const bool gadget = cell >= kQuickWeapons;
    const int across = gadget ? 4 : 5;
    const int row = (gadget ? cell - kQuickWeapons : cell) / across;
    const int column = (gadget ? cell - kQuickWeapons : cell) % across + dx;

    // Up and down stay in the grid.
    if (dy != 0) {
        return gadget ? kQuickWeapons + wrapped(row, dy, 2) * 4 + column
                      : wrapped(row, dy, 4) * 5 + column;
    }

    // Inside the row.
    if (column >= 0 && column < across) {
        return (gadget ? kQuickWeapons : 0) + row * across + column;
    }

    // From the gadgets to the weapons, two rows lower.
    if (gadget) {
        return (row + 2) * 5 + (column < 0 ? 4 : 0);
    }

    // The weapons' upper rows wrap; the lower ones go on to the gadgets.
    if (row < 2) {
        return row * 5 + wrapped(column, 0, 5);
    }

    return kQuickWeapons + (row - 2) * 4 + (column < 0 ? 3 : 0);
}

// The item selected after `button` is pressed on `cell` of the grid `g`; `cell` where the button
// does nothing there.
inline int next_cell(const Grid& g, int cell, std::uint16_t button) {
    const int dx = button == kbm::kRight ? 1 : button == kbm::kLeft ? -1 : 0;
    const int dy = button == kbm::kDown ? 1 : button == kbm::kUp ? -1 : 0;

    // The ring turns by L1 and R1 alone.
    if (g.kind == OPENRAC_RAC3_GRID_RING) {
        const int turn = button == kbm::kR1 ? 1 : button == kbm::kL1 ? -1 : 0;

        return wrapped(cell, turn, g.count);
    }

    // The others go by the d-pad alone.
    if (dx == 0 && dy == 0) {
        return cell;
    }

    switch (g.kind) {
        case OPENRAC_RAC3_GRID_WEAPONS:
            return weapons_step(cell, dx, dy);
        case OPENRAC_RAC3_GRID_GADGETS:
            return gadgets_step(cell, dx, dy);
        case OPENRAC_RAC3_GRID_QUICK:
            return quick_step(cell, dx, dy);
        case OPENRAC_RAC3_GRID_ITEMS:
            return items_step(cell, dx, dy);
        case OPENRAC_RAC3_GRID_SKINS:
            // Up and down alone; the list has ends.
            return cell + dy >= 0 && cell + dy < g.count ? cell + dy : cell;
        default:
            // A strip has ends.
            return cell + dx >= 0 && cell + dx < g.count ? cell + dx : cell;
    }
}

// The first button of a shortest way from the grid's selected item to `target`, 0 for none.
inline std::uint16_t first_step(const Grid& g, int target) {
    constexpr std::array<std::uint16_t, 6> kButtons =
        {kbm::kLeft, kbm::kRight, kbm::kUp, kbm::kDown, kbm::kL1, kbm::kR1};
    std::vector<std::uint16_t> first(static_cast<std::size_t>(g.count), 0);
    std::vector<int> line = {g.selected};

    // The items, nearest first: `first` has the button that starts the way to each.
    for (std::size_t i = 0; i < line.size(); ++i) {
        const int cell = line[i];

        // Every step from this item.
        for (const std::uint16_t button : kButtons) {
            const int to = next_cell(g, cell, button);

            // Seen before, or the start itself.
            if (to == g.selected || to < 0 || to >= g.count
                || first[static_cast<std::size_t>(to)] != 0) {
                continue;
            }

            first[static_cast<std::size_t>(to)] =
                cell == g.selected ? button : first[static_cast<std::size_t>(cell)];
            line.push_back(to);
        }
    }

    return target >= 0 && target < g.count ? first[static_cast<std::size_t>(target)]
                                           : std::uint16_t{0};
}

// The item of `g` at (`px`, `py`), -1 for none.
inline int cell_at(const Grid& g, float px, float py) {
    // The first item whose box holds the point; one out of sight has none.
    for (int i = 0; i < g.count; ++i) {
        const openrac_rac3_grid_cell& c = g.cells[i];

        if (px >= c.x0 && px < c.x1 && py >= c.y0 && py < c.y1) {
            return i;
        }
    }

    return -1;
}

// Whether pointing at an item selects it. Not on the ring, whose slot is what the next click fills,
// nor on a strip or the skins, which scroll away under the pointer.
inline bool hover_selects(const Grid& g) {
    return g.kind != OPENRAC_RAC3_GRID_RING && g.kind != OPENRAC_RAC3_GRID_STRIP
           && g.kind != OPENRAC_RAC3_GRID_SKINS;
}

// Whether a click on an item that is not selected also presses Cross once there. At a vendor the
// first click only brings the item to the middle, and Cross does nothing on the ring and the items.
inline bool click_confirms(const Grid& g) {
    return hover_selects(g) && g.kind != OPENRAC_RAC3_GRID_ITEMS;
}

// Whether a click on the selected item presses Cross.
inline bool selected_confirms(const Grid& g) {
    return click_confirms(g) || g.kind == OPENRAC_RAC3_GRID_STRIP
           || g.kind == OPENRAC_RAC3_GRID_SKINS;
}

// An item the selection is on its way to: a step, a look at the selection, the next.
class GridSeek {
public:
    // Goes to `cell` of a grid of `kind`; `confirm` presses Cross there.
    void start(openrac_rac3_grid_kind kind, int cell, bool confirm) {
        active_ = true;
        confirm_ = confirm;
        kind_ = kind;
        target_ = cell;
        from_ = -1;
        wait_ = 0;
        steps_ = OPENRAC_RAC3_GRID_CELLS_MAX;
    }

    // Stops where the selection is.
    void stop() { active_ = false; }

    // Whether it goes to `cell` of a grid of `kind`.
    [[nodiscard]] bool to(openrac_rac3_grid_kind kind, int cell) const {
        return active_ && kind_ == kind && target_ == cell;
    }

    // Presses Cross at the end of a way that was only a hover's.
    void confirm() { confirm_ = true; }

    // The button to press this tick, 0 for none, with the `count` grids at `grids` up and `idle`
    // whether the last press is over.
    std::uint16_t update(const Grid* grids, int count, bool idle) {
        const Grid* g = nullptr;

        // Its own grid.
        for (int i = 0; i < count; ++i) {
            g = grids[i].kind == kind_ ? &grids[i] : g;
        }

        // Not on its way, the page is gone, or the game does not answer.
        if (!active_ || g == nullptr || ++wait_ > kAnswerTicks) {
            active_ = false;
            return 0;
        }

        // The last press runs or has not been answered, or the strip still scrolls.
        if (!idle || g->ready == 0 || g->selected == from_) {
            return 0;
        }

        // There: Cross for a click.
        if (g->selected == target_) {
            active_ = false;
            return confirm_ ? kbm::kCross : std::uint16_t{0};
        }

        const std::uint16_t step = first_step(*g, target_);

        // No way there, or a way without an end.
        if (step == 0 || steps_-- <= 0) {
            active_ = false;
            return 0;
        }

        from_ = g->selected;
        wait_ = 0;

        return step;
    }

private:
    // The ticks the game gets to answer a step.
    static constexpr int kAnswerTicks = 30;

    bool active_ = false;
    bool confirm_ = false;
    openrac_rac3_grid_kind kind_ = OPENRAC_RAC3_GRID_WEAPONS;
    int target_ = 0;
    int from_ = -1;  // the item selected at the last step
    int wait_ = 0;   // ticks since the last step
    int steps_ = 0;  // steps left
};

}  // namespace kbm3
