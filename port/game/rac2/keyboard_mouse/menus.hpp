// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Going Commando's own menus under the mouse, apart from the game so they are tested alone: menus
// by the texts the game drew, its grids and Quick Select ring followed by their selection, and the
// vendor's strip. The parts every game shares are in game/common/keyboard_mouse/kbm.hpp.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "game/common/keyboard_mouse/kbm.hpp"

namespace kbm {

// ---- Menus by their texts (Going Commando) ----
//
// A menu whose items are texts the game drew this frame: the text under the pointer, the list it is
// in (texts of its height one above the other, centred alike, or side by side on its line) and the
// list's selected item, drawn in a colour of its own while the rest share one.

// The most texts a menu's list is read with; texts past it are left out.
inline constexpr int kTextListMax = 128;

// A text the game drew this frame, seen as a menu item: its element, colour, box and icon.
struct MenuText {
    std::uint32_t element = 0;  // the game's text element, 0 for a plain print (in no list)
    std::uint32_t colour = 0;   // ABGR, alpha 0x80 full
    // Its box on the screen: left, top, right, bottom.
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    int cell = -1;  // its first button icon's cell (key_prompts.h), -1 none

    // Whether it is drawn: not fully transparent, and with a box of some size.
    [[nodiscard]] bool shown() const { return (colour >> 24) != 0 && x1 > x0 && y1 > y0; }

    // Returns the centre of its box across.
    [[nodiscard]] float cx() const { return (x0 + x1) * 0.5f; }

    // Returns the centre of its box down.
    [[nodiscard]] float cy() const { return (y0 + y1) * 0.5f; }
};

// What the pointer is on in a menu of texts, and the d-pad steps that take the selection there.
struct TextNav {
    int hit = -1;            // the text under the pointer
    int selected = -1;       // its list's selected text, -1 unknown
    std::uint16_t step = 0;  // the d-pad's step from the selected text toward the hit one, 0 there
    int steps = 0;           // how many of them: the items between, in the list's order
    bool scrolls = false;    // a list that scrolls round its middle (the items move, not the frame)
};

// The pointer's margin round a text (assumed: the rows' boxes are taller than their letters).
inline constexpr float kTextMarginX = 6.0f;
inline constexpr float kTextMarginY = 5.0f;

// A list's selected item among its texts in order: the one whose colour is its own while the rest
// share one; else, in a list that scrolls round its middle (an odd count, the colours alike from
// both ends, not all one: the ends faded), the middle one (`scrolls` set). -1 when neither.
inline int selected_text(const MenuText* t, const int* list, int count, bool* scrolls) {
    // Look for the one text whose colour no other text in the list shares.
    for (int a = 0; a < count; ++a) {
        int same = 0;

        // Count the texts that share this one's colour, itself included.
        for (int b = 0; b < count; ++b) {
            same += t[list[b]].colour == t[list[a]].colour ? 1 : 0;
        }

        // Its colour is its own: the selected one if the rest share theirs.
        if (same == 1) {
            const std::uint32_t rest = t[list[a == 0 ? 1 : 0]].colour;
            bool shared = true;

            // Every other text must share one colour for this one to stand out.
            for (int b = 0; b < count; ++b) {
                shared = shared && (b == a || t[list[b]].colour == rest);
            }

            // The rest agree on one colour: this lone one is the selected item.
            if (shared) {
                return list[a];
            }

            // A lone colour among mixed ones tells nothing; try the faded ends next.
            break;
        }
    }

    // Faded ends round a middle.
    if (count % 2 == 1) {
        bool mirrored = true;
        bool one = true;

        // Compare each text's colour with its mirror's from the other end, and with the first's.
        for (int i = 0; i < count; ++i) {
            mirrored = mirrored && t[list[i]].colour == t[list[count - 1 - i]].colour;
            one = one && t[list[i]].colour == t[list[0]].colour;
        }

        // Alike from both ends but not all one: the ends fade, so the middle one is selected.
        if (mirrored && !one) {
            *scrolls = true;
            return list[count / 2];
        }
    }

    return -1;
}

// Returns the first shown text among the `n` texts `t` the pointer at (`px`, `py`) is on, -1 for
// none.
inline int text_under(const MenuText* t, int n, float px, float py) {
    int hit = -1;

    // The first shown text the pointer is on.
    for (int i = 0; i < n && hit < 0; ++i) {
        // The pointer counts as on a text within a margin round its box.
        if (t[i].shown() && px >= t[i].x0 - kTextMarginX && px <= t[i].x1 + kTextMarginX
            && py >= t[i].y0 - kTextMarginY && py <= t[i].y1 + kTextMarginY) {
            hit = i;
        }
    }

    return hit;
}

// The list texts round a hit text: those in its column and those on its line.
struct TextLines {
    int column[kTextListMax] = {};  // the texts in its column, in the order drawn
    int row[kTextListMax] = {};     // the texts on its line, in the order drawn
    int in_column = 0;              // How many of column are in use.
    int in_row = 0;                 // How many of row are in use.
};

// Returns the texts of `h`'s height among the `n` texts `t` in its column (centred alike) and on
// its line.
inline TextLines text_lines(const MenuText* t, int n, const MenuText& h) {
    const float height = h.y1 - h.y0;
    TextLines lines;

    // The texts of its height in its column (centred alike) and on its line.
    for (int i = 0; i < n; ++i) {
        // Only the game's shown list texts (an element, or a plain print) of the same height.
        if (!t[i].shown() || t[i].element == 0 || std::abs((t[i].y1 - t[i].y0) - height) > 1.0f) {
            continue;
        }

        // Texts centred alike, within 4 pixels, stand one above the other in one column.
        if (std::abs(t[i].cx() - h.cx()) <= 4.0f && lines.in_column < kTextListMax) {
            lines.column[lines.in_column++] = i;
        }

        // Texts whose tops line up, within 3 pixels, stand side by side on one line.
        if (std::abs(t[i].y0 - h.y0) <= 3.0f && lines.in_row < kTextListMax) {
            lines.row[lines.in_row++] = i;
        }
    }

    return lines;
}

// Sets `nav`'s d-pad step and steps from its selected text to its hit one, both in the `count`
// texts `list` of `t`, in order down when `vertical`, else across.
inline void step_toward(
    const MenuText* t, const int* list, int count, bool vertical, TextNav& nav
) {
    const MenuText& h = t[nav.hit];
    const MenuText& s = t[nav.selected];

    // The step goes from the selected text toward the hit one: up when the hit one is higher.
    if (vertical) {
        nav.step = h.cy() < s.cy() ? kUp : kDown;
    } else {
        nav.step = h.cx() < s.cx() ? kLeft : kRight;
    }

    int at_hit = 0;
    int at_selected = 0;

    // Find both texts' places in the list; the distance between them is the number of steps.
    for (int i = 0; i < count; ++i) {
        at_hit = list[i] == nav.hit ? i : at_hit;
        at_selected = list[i] == nav.selected ? i : at_selected;
    }

    nav.steps = std::abs(at_hit - at_selected);
}

// Finds the text under the pointer at (`px`, `py`) among the `n` texts `t`, the list it is in, and
// the d-pad steps from that list's selected text to it.
inline TextNav text_nav(const MenuText* t, int n, float px, float py) {
    TextNav nav;

    nav.hit = text_under(t, n, px, py);

    // On no text: nothing to point at.
    if (nav.hit < 0) {
        return nav;
    }

    TextLines lines = text_lines(t, n, t[nav.hit]);

    // A list runs down when its column holds at least as many texts as its line.
    const bool vertical = lines.in_column >= lines.in_row;
    int* list = vertical ? lines.column : lines.row;
    const int count = vertical ? lines.in_column : lines.in_row;

    // Fewer than three: no colour of its own to tell the selected one by.
    if (count < 3) {
        return nav;
    }

    // In order down or across.
    std::sort(list, list + count, [&](int a, int b) {
        return vertical ? t[a].cy() < t[b].cy() : t[a].cx() < t[b].cx();
    });

    nav.selected = selected_text(t, list, count, &nav.scrolls);

    // The selected one known and not the hit one: steps toward it.
    if (nav.selected >= 0 && nav.selected != nav.hit) {
        step_toward(t, list, count, vertical, nav);
    }

    return nav;
}

// ---- Going Commando's grids: following the selection frame ----
//
// A grid (weapons, gadgets, items, Quick Select) draws its cells with one GUI sprite element moved
// from cell to cell, and its selection frame with another drawn once. The frame's element is not
// known up front: the first step pressed shows it (the element drawn once that moved by a cell).
// A click on a cell steps the frame there, a step at a time, watching it move, then confirms.

// A GUI sprite the game drew this frame, as the grids and the Quick Select ring see it.
struct GuiSprite {
    std::uint32_t element = 0;  // the sprite element (its guest address)
    float x = 0.0f, y = 0.0f;   // its centre, game pixels
    float frame = 0.0f;         // its shape's frame (+0x38: a ring's highlight's slot)
};

// The most GUI sprites kept from one frame for the grids and the ring.
inline constexpr int kGridSpritesMax = 256;
// How near a cell's centre a click must be, and how near the frame counts as there (pixels).
inline constexpr float kGridCellReach = 30.0f;
inline constexpr float kGridThere = 6.0f;
// Ticks to wait for the frame to move after a step, and steps at most for one click.
inline constexpr int kGridWaitTicks = 14;
inline constexpr int kGridMaxSteps = 40;

// A place on the screen, game pixels.
struct GridPoint {
    float x = 0.0f;  // across
    float y = 0.0f;  // down
};

// Takes a grid's selection frame to a clicked cell: presses the d-pad a step at a time, watches the
// frame move, and confirms there when the click asked for it.
class GridSeek {
public:
    // Forgets the seek and the frame's element.
    void reset() { *this = GridSeek{}; }

    // Whether a seek is under way.
    [[nodiscard]] bool active() const { return m_active; }

    // Whether the selection frame's element is known.
    [[nodiscard]] bool known() const { return m_cursor != 0; }

    // The button let go on the cell it went to: true when the frame is there already, for the
    // caller to confirm now; on its way, it confirms when there.
    bool confirm() {
        // Still on its way: confirm on arrival instead of now.
        if (m_active) {
            m_confirm = true;
            return false;
        }

        return m_arrived;
    }

    // A click (confirm) or the pointer resting (no confirm) at (px, py): true when it is on a
    // grid's cell, which the frame then goes to.
    bool seek(const GuiSprite* s, int n, float px, float py, bool confirm) {
        GridPoint cell;

        // Off every grid cell: nothing to seek.
        if (!cell_at(s, n, GridPoint{px, py}, &cell)) {
            return false;
        }

        const float tx = cell.x;
        const float ty = cell.y;

        // Already on its way there: nothing new.
        if (m_active && std::abs(tx - m_tx) < 1.0f && std::abs(ty - m_ty) < 1.0f) {
            m_confirm = m_confirm || confirm;
            return true;
        }

        m_active = true;
        m_arrived = false;
        m_tx = tx;
        m_ty = ty;
        m_confirm = confirm;
        m_steps = 0;
        m_blocked = 0;
        m_probe = 0;
        m_wait = 0;

        return true;
    }

    // A tick with the last frame's sprites: the pad button to press now (0 none). `idle`: the
    // last press is over.
    std::uint16_t update(const GuiSprite* s, int n, bool idle) {
        // No seek under way: no button to press.
        if (!m_active) {
            return 0;
        }

        // A step out: wait for the frame to move and settle.
        if (m_wait > 0) {
            --m_wait;

            // The step's move not seen and settled yet: press nothing more.
            if (!settled(s, n)) {
                return 0;
            }
        }

        // The last press is still held; the next waits for its release.
        if (!idle) {
            return 0;
        }

        float hx = 0.0f;
        float hy = 0.0f;

        // The frame not known: a probe step shows it.
        if (m_cursor == 0 || !once(s, n, m_cursor, &hx, &hy)) {
            m_cursor = 0;
            return probe(s, n);
        }

        const float dx = m_tx - hx;
        const float dy = m_ty - hy;

        // There: confirm if clicked.
        if (std::abs(dx) <= kGridThere && std::abs(dy) <= kGridThere) {
            m_active = false;
            m_arrived = !m_confirm;
            return m_confirm ? kCross : 0;
        }

        const int axis = step_axis(dx, dy);

        // Both ways blocked, or no way left to go on the other axis: give up.
        if (axis == 0) {
            m_active = false;
            return 0;
        }

        // Too many steps for one click: the frame is not following, so stop.
        if (++m_steps > kGridMaxSteps) {
            m_active = false;
            return 0;
        }

        const std::uint16_t step = step_button(axis == 1, axis == 1 ? dx > 0.0f : dy > 0.0f);

        start(s, n, axis);

        return step;
    }

private:
    // Returns the d-pad step one way along an axis: right or left `across`, else down or up.
    static std::uint16_t step_button(bool across, bool positive) {
        // Across: right the positive way, else left.
        if (across) {
            return positive ? kRight : kLeft;
        }

        return positive ? kDown : kUp;
    }

    // Returns the axis of the next step toward a cell `dx`, `dy` away (1 across, 2 down): the
    // longer way, or the other when that way does not move the frame. 0 when both ways are
    // blocked, or the other has no way left to go.
    [[nodiscard]] int step_axis(float dx, float dy) const {
        const bool across = std::abs(dx) >= std::abs(dy);
        int axis = across ? 1 : 2;

        // That way does not move it: the other, while it has a way to go.
        if ((m_blocked & axis) != 0) {
            axis = axis == 1 ? 2 : 1;
            const float other = axis == 1 ? dx : dy;

            // Both ways blocked, or no way left to go on the other axis: none.
            if ((m_blocked & axis) != 0 || std::abs(other) <= kGridThere) {
                return 0;
            }
        }

        return axis;
    }

    // The nearest cell of a grid to `at`, into `cell`: a sprite element drawn three times or
    // more. Returns false for none (`cell` then unchanged).
    static bool cell_at(const GuiSprite* s, int n, GridPoint at, GridPoint* cell) {
        const float px = at.x;
        const float py = at.y;
        float best = kGridCellReach * kGridCellReach;
        bool found = false;

        // Pick the nearest cell sprite within reach of the point.
        for (int i = 0; i < n; ++i) {
            const float d = (s[i].x - px) * (s[i].x - px) + (s[i].y - py) * (s[i].y - py);

            // Skip sprites out of reach, no nearer, or drawn under three times (no cell).
            if (std::abs(s[i].x - px) > kGridCellReach || std::abs(s[i].y - py) > kGridCellReach
                || d >= best || count(s, n, s[i].element) < 3) {
                continue;
            }

            best = d;
            cell->x = s[i].x;
            cell->y = s[i].y;
            found = true;
        }

        return found;
    }

    // Returns how many sprites in `s` use `element`.
    static int count(const GuiSprite* s, int n, std::uint32_t element) {
        int c = 0;

        // A cell's element is drawn once per cell, so the count tells cells from the frame.
        for (int i = 0; i < n; ++i) {
            c += s[i].element == element ? 1 : 0;
        }

        return c;
    }

    // An element drawn exactly once, and where.
    static bool once(const GuiSprite* s, int n, std::uint32_t element, float* x, float* y) {
        int c = 0;

        // The frame is drawn once, so an element seen more than once is not it.
        for (int i = 0; i < n; ++i) {
            // Keep this sprite's place; the count says whether it was the only one.
            if (s[i].element == element) {
                *x = s[i].x;
                *y = s[i].y;
                ++c;
            }
        }

        return c == 1;
    }

    // A step pressed: where every element drawn once was.
    void start(const GuiSprite* s, int n, int axis) {
        m_before_count = 0;

        // Remember every element drawn once: the frame is one of them.
        for (int i = 0; i < n && m_before_count < kBeforeMax; ++i) {
            // Drawn once: a candidate for the frame.
            if (count(s, n, s[i].element) == 1) {
                m_before[static_cast<std::size_t>(m_before_count++)] = s[i];
            }
        }

        m_axis = axis;
        m_wait = kGridWaitTicks;
        m_moved = false;
        m_last_x = -1.0f;
        m_last_y = -1.0f;
    }

    // Still waiting for the step's move: false. Once the frame has moved and stays put, true; a
    // step that moved nothing marks its way blocked.
    bool settled(const GuiSprite* s, int n) {
        // The frame not known yet: the element drawn once that moved a cell along the step.
        if (m_cursor == 0) {
            learn(s, n);

            // No frame found this tick: keep waiting until the wait runs out.
            if (m_cursor == 0) {
                // The wait ran out with nothing found: that way does not move the frame.
                if (m_wait == 0) {
                    m_blocked |= m_axis;
                }

                return m_wait == 0;
            }
        }

        float x = 0.0f;
        float y = 0.0f;

        // The frame not drawn once this tick: wait until the time runs out.
        if (!once(s, n, m_cursor, &x, &y)) {
            return m_wait == 0;
        }

        const bool still = std::abs(x - m_last_x) < 0.5f && std::abs(y - m_last_y) < 0.5f;

        m_last_x = x;
        m_last_y = y;

        // Watch for the frame's first move away from its place before the step.
        if (!m_moved) {
            // Compare the frame with its place before the step.
            for (int i = 0; i < m_before_count; ++i) {
                const GuiSprite& b = m_before[static_cast<std::size_t>(i)];

                m_moved = m_moved
                          || (b.element == m_cursor
                              && (std::abs(b.x - x) >= 2.0f || std::abs(b.y - y) >= 2.0f));
            }
        }

        // It moved and has stopped: the step is done.
        if (m_moved && still) {
            m_wait = 0;
            return true;
        }

        // No move in time: that way is blocked (an edge).
        if (m_wait == 0 && !m_moved) {
            m_blocked |= m_axis;
        }

        return m_wait == 0;
    }

    // The element drawn once, before and now, that moved along the step's axis (either way: a
    // grid wraps round at its edges) onto a grid's cell.
    void learn(const GuiSprite* s, int n) {
        // Look among the elements drawn once for one that moved a cell along the step.
        for (int i = 0; i < m_before_count; ++i) {
            const GuiSprite& b = m_before[static_cast<std::size_t>(i)];
            float x = 0.0f;
            float y = 0.0f;

            // No longer drawn once: not the frame.
            if (!once(s, n, b.element, &x, &y)) {
                continue;
            }

            const float along = m_axis == 1 ? std::abs(x - b.x) : std::abs(y - b.y);
            const float off = m_axis == 1 ? std::abs(y - b.y) : std::abs(x - b.x);

            // A move under 4 pixels, or more across than along, is not the frame following.
            if (along < 4.0f || off >= along) {
                continue;
            }

            // It sits on a cell now (within the frame's reach of one).
            GridPoint cell;

            // The frame stops on a cell, so the mover must now sit on one.
            if (cell_at(s, n, GridPoint{x, y}, &cell) && std::abs(cell.x - x) <= kGridThere
                && std::abs(cell.y - y) <= kGridThere) {
                m_cursor = b.element;
                m_blocked = 0;
                m_moved = true;
                m_last_x = -1.0f;
                return;
            }
        }
    }

    // Where the frame likely is: the one element drawn once that sits on a cell.
    static void guess(const GuiSprite* s, int n, float* x, float* y) {
        int found = 0;

        // Count the elements drawn once that sit on a cell.
        for (int i = 0; i < n; ++i) {
            GridPoint cell;

            // Drawn once and on a cell: the frame, if it is the only one.
            if (count(s, n, s[i].element) == 1 && cell_at(s, n, GridPoint{s[i].x, s[i].y}, &cell)
                && std::abs(cell.x - s[i].x) <= kGridThere
                && std::abs(cell.y - s[i].y) <= kGridThere) {
                *x = s[i].x;
                *y = s[i].y;
                ++found;
            }
        }

        // None or several: start from the middle of the 512 by 416 screen (assumed).
        if (found != 1) {
            *x = 256.0f;
            *y = 208.0f;
        }
    }

    // The frame not known: steps toward the cell, then away, across and down, until one shows it.
    std::uint16_t probe(const GuiSprite* s, int n) {
        // The probe steps: toward the cell and away, across and then down.
        static constexpr int kProbes = 4;

        // Every probe step tried and no frame shown: give up.
        if (m_probe >= kProbes) {
            m_active = false;
            return 0;
        }

        const int p = m_probe++;
        const bool across = p < 2;
        const bool toward = (p % 2) == 0;
        // From the frame's likely place (the one element drawn once on a cell), else the middle.
        float fx = 256.0f;
        float fy = 208.0f;

        guess(s, n, &fx, &fy);
        const float d = across ? m_tx - fx : m_ty - fy;
        const bool positive = (d >= 0.0f) == toward;
        const std::uint16_t step = step_button(across, positive);

        start(s, n, across ? 1 : 2);

        return step;
    }

    // The most elements drawn once kept from before a step.
    static constexpr int kBeforeMax = 64;
    bool m_active = false;                     // A seek is under way.
    bool m_confirm = false;                    // Press Cross once there.
    bool m_arrived = false;                    // the last seek ended on its cell, not yet confirmed
    float m_tx = 0.0f, m_ty = 0.0f;            // The cell's centre it goes to.
    std::uint32_t m_cursor = 0;                // The frame's element, 0 not known yet.
    int m_steps = 0;                           // Steps pressed for this seek.
    int m_blocked = 0;                         // 1 across, 2 down: steps that way moved nothing
    int m_probe = 0;                           // Probe steps tried.
    int m_wait = 0;                            // Ticks left to wait for a step's move.
    int m_axis = 0;                            // The last step's axis: 1 across, 2 down.
    bool m_moved = false;                      // The frame has moved since the step.
    float m_last_x = -1.0f, m_last_y = -1.0f;  // The frame's place last tick.
    std::array<GuiSprite, kBeforeMax> m_before{};  // The elements drawn once before the step.
    int m_before_count = 0;                        // How many of m_before are in use.
};

// ---- Going Commando's Quick Select ring ----
//
// The Quick Select page draws its ring of eight slots as sprites all centred on the ring's middle,
// its highlight among them: the highlight's frame (+0x38) is its slot, 0 the top right one,
// going round clockwise (measured). Cross on the grid's weapon picks it up; then R1 moves the highlight one slot on, L1
// one back, and Cross puts the weapon there. The highlight's element is found by the first R1
// (the element at the middle whose frame moved). A click on a slot (or the grid's weapon dragged
// onto it) does all of that.

// The Quick Select ring's slots (measured).
inline constexpr int kRingSlots = 8;
inline constexpr int kRingPieces = 8;        // sprites drawn at one place that make a ring
inline constexpr float kRingInner = 45.0f;   // a slot's distance from the middle (pixels)
inline constexpr float kRingOuter = 115.0f;  // The farthest a slot is from the middle (pixels).

// Takes the Quick Select ring's highlight to a clicked slot: picks the weapon up with Cross,
// presses R1 or L1 a slot at a time, then Cross puts the weapon there.
class RingSeek {
public:
    // Forgets the seek and the highlight's element.
    void reset() { *this = RingSeek{}; }

    // Whether a seek is under way.
    [[nodiscard]] bool active() const { return m_active; }

    // The ring's slot at (px, py), -1 for none (no ring drawn, or off its slots).
    static int slot_at(const GuiSprite* s, int n, float px, float py) {
        float cx = 0.0f;
        float cy = 0.0f;

        // No ring drawn: no slot.
        if (!middle(s, n, &cx, &cy)) {
            return -1;
        }

        const float dx = px - cx;
        const float dy = py - cy;
        const float d = std::sqrt(dx * dx + dy * dy);

        // Too near the middle or past the ring: off its slots.
        if (d < kRingInner || d > kRingOuter) {
            return -1;
        }

        // Clockwise from the top, in eighths; the slots count from the top right one.
        const float turn = std::atan2(dx, -dy) / (2.0f * 3.14159265f);
        const int k = static_cast<int>(std::lround(turn * kRingSlots)) - 1;

        return ((k % kRingSlots) + kRingSlots) % kRingSlots;
    }

    // Pick the grid's weapon up, take the highlight to `slot`, then put it there.
    void seek(int slot) {
        m_active = true;
        m_target = slot;
        m_wait = 0;
        m_steps = 0;
        m_picked = false;
    }

    // A tick with the last frame's sprites: the pad button to press now (0 none).
    std::uint16_t update(const GuiSprite* s, int n, bool idle) {
        // No seek under way: no button to press.
        if (!m_active) {
            return 0;
        }

        // A press out: wait for the highlight's frame to change.
        if (waiting(s, n)) {
            return 0;
        }

        // The last press is still held; the next waits for its release.
        if (!idle) {
            return 0;
        }

        // First the weapon picked up (the ring then follows R1 and L1), and a moment for it.
        if (!m_picked) {
            m_picked = true;
            m_pause = kRingPickTicks;
            return kCross;
        }

        // Give the pick-up its moment before the first R1.
        if (m_pause > 0) {
            --m_pause;
            return 0;
        }

        const int at = m_cursor == 0 ? -1 : slot_of(s, n, m_cursor);

        // Not known: R1 shows it.
        if (at < 0) {
            m_cursor = 0;
            return press(s, n, kR1);
        }

        // The highlight is on the slot: Cross puts the weapon there.
        if (at == m_target) {
            m_active = false;
            return kCross;
        }

        // More presses than slots: the highlight is not following, so stop.
        if (++m_steps > kRingSlots) {
            m_active = false;
            return 0;
        }

        // The shorter way round: R1 when the slot is half the ring ahead or less, else L1.
        const int ahead = ((m_target - at) % kRingSlots + kRingSlots) % kRingSlots;

        return press(s, n, ahead <= kRingSlots / 2 ? kR1 : kL1);
    }

private:
    // A press out: counts down the wait for the highlight's frame to change. Returns true while
    // the tick presses nothing: the highlight not moved yet with time left, or nothing moved in
    // time (the seek then ends).
    bool waiting(const GuiSprite* s, int n) {
        // No press out: nothing to wait for.
        if (m_wait <= 0) {
            return false;
        }

        --m_wait;

        // The highlight not moved yet and time left: keep waiting.
        if (!moved(s, n) && m_wait > 0) {
            return true;
        }

        // Nothing moved in time: give up.
        if (m_wait == 0 && !moved(s, n)) {
            m_active = false;
            return true;
        }

        m_wait = 0;

        return false;
    }

    // The ring's middle: a place where kRingPieces elements or more are drawn.
    static bool middle(const GuiSprite* s, int n, float* cx, float* cy) {
        // Find a place where a whole ring's pieces are drawn.
        for (int i = 0; i < n; ++i) {
            int at = 0;

            // Count the sprites drawn at the same place as this one.
            for (int j = 0; j < n; ++j) {
                at += s[j].x == s[i].x && s[j].y == s[i].y ? 1 : 0;
            }

            // Enough pieces at one place: the ring's middle.
            if (at >= kRingPieces) {
                *cx = s[i].x;
                *cy = s[i].y;
                return true;
            }
        }

        return false;
    }

    // An element's slot by its frame (a whole number, 0 to 7), -1 when not drawn or not one.
    static int slot_of(const GuiSprite* s, int n, std::uint32_t element) {
        // The element's first sprite carries the slot in its frame.
        for (int i = 0; i < n; ++i) {
            // Its frame is a slot only when it is a whole number in range.
            if (s[i].element == element) {
                const float f = s[i].frame;
                const int k = static_cast<int>(std::lround(f));

                return std::abs(f - static_cast<float>(k)) < 0.01f && k >= 0 && k < kRingSlots ? k
                                                                                               : -1;
            }
        }

        return -1;
    }

    // A press: the frames of the elements at the middle before it.
    std::uint16_t press(const GuiSprite* s, int n, std::uint16_t button) {
        float cx = 0.0f;
        float cy = 0.0f;

        m_before_count = 0;

        // No ring on screen: nothing to press for.
        if (!middle(s, n, &cx, &cy)) {
            m_active = false;
            return 0;
        }

        // Remember the sprites at the middle, the highlight among them.
        for (int i = 0; i < n && m_before_count < kBeforeMax; ++i) {
            // At the middle: part of the ring.
            if (s[i].x == cx && s[i].y == cy) {
                m_before[static_cast<std::size_t>(m_before_count++)] = s[i];
            }
        }

        m_wait = kGridWaitTicks;

        return button;
    }

    // The highlight's frame changed since the press (and, not known yet, which element it is).
    bool moved(const GuiSprite* s, int n) {
        // Look for the element whose frame changed slot since the press.
        for (int i = 0; i < m_before_count; ++i) {
            const GuiSprite& b = m_before[static_cast<std::size_t>(i)];

            // The highlight known: only its own element counts.
            if (m_cursor != 0 && b.element != m_cursor) {
                continue;
            }

            const int was = slot_of(m_before.data(), m_before_count, b.element);
            const int now = slot_of(s, n, b.element);

            // A slot before and a different one now: this is the highlight, and it moved.
            if (was >= 0 && now >= 0 && now != was) {
                m_cursor = b.element;
                return true;
            }
        }

        return false;
    }

    // The most sprites at the middle kept from before a press.
    static constexpr int kBeforeMax = 32;
    // Ticks to wait after the pick-up before the first R1 (assumed).
    static constexpr int kRingPickTicks = 8;
    bool m_active = false;                         // A seek is under way.
    bool m_picked = false;                         // The weapon is picked up.
    int m_pause = 0;                               // Ticks left of the pick-up's wait.
    int m_target = 0;                              // The slot it goes to.
    std::uint32_t m_cursor = 0;                    // The highlight's element, 0 not known yet.
    int m_wait = 0;                                // Ticks left to wait for a press's move.
    int m_steps = 0;                               // Presses for this seek.
    std::array<GuiSprite, kBeforeMax> m_before{};  // The sprites at the middle before the press.
    int m_before_count = 0;                        // How many of m_before are in use.
};

// ---- Going Commando's vendor ----

// Its strip of item icons (40 pixels, 56 apart, plain quads) keeps the selected one in the middle
// of the screen and slides under it. Above the strip the panel shows the item: Cross buys it.
inline constexpr float kGcStripStep = 56.0f;
inline constexpr int kGcNoIcon = 1000;  // What gc_strip_steps returns for no icon.

// An icon of the vendor's strip, as its box on the screen.
struct StripIcon {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;  // Its box: left, top, right, bottom.

    // Returns the centre of its box across.
    [[nodiscard]] float cx() const { return (x0 + x1) * 0.5f; }
};

// The d-pad's steps from the selected icon (the one nearest the screen's middle) to the one at
// (px, py), right for more; kGcNoIcon for no icon there.
inline int gc_strip_steps(const StripIcon* icons, int count, float px, float py) {
    int hit = -1;
    int middle = -1;

    // Find the icon under the pointer and the one nearest the screen's middle.
    for (int i = 0; i < count; ++i) {
        const StripIcon& c = icons[i];

        // The pointer is on this icon.
        if (px >= c.x0 && px < c.x1 && py >= c.y0 && py < c.y1) {
            hit = i;
        }

        // Nearer the middle than the best so far: the selected icon.
        if (middle < 0
            || std::abs(c.cx() - kScreenWidth * 0.5f)
                   < std::abs(icons[middle].cx() - kScreenWidth * 0.5f)) {
            middle = i;
        }
    }

    // No icon under the pointer: nothing to step to.
    if (hit < 0) {
        return kGcNoIcon;
    }

    return static_cast<int>(std::lround((icons[hit].cx() - icons[middle].cx()) / kGcStripStep));
}

// Whether (px, py) is on the item's panel (measured on the screen).
inline bool gc_vendor_panel(float px, float py) {
    return px >= 146.0f && px <= 370.0f && py >= 99.0f && py <= 245.0f;
}

}  // namespace kbm
