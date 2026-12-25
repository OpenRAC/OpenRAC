// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame every online screen stands in: the game's own menu shapes, a title plate, a plate of
// commands and a bracket at either side, with the main panel between them. Their corners keep their
// form and what is between them stretches, so the frame fits 4:3 and 16:9.

#pragma once

#include <string_view>

#include "mpui/front/ui.h"

namespace openrac::mpui::front {

// The places a screen puts its parts in.
struct Frame {
    Area body;       // Inside the main panel.
    Area hint_left;  // The three bands of commands.
    Area hint_middle;
    Area hint_right;
};

// Returns the frame's places on a picture `width` units wide.
Frame frame_places(float width);

// Draws the frame with `title` on its plate and returns its places.
Frame draw_frame(Ui& ui, std::string_view title);

// From a popup's sides to the area inside.
inline constexpr float kPopupInset = 18.0f;

// Draws a popup's panel over `box`, the game's own, with `title` in its upper band. Returns the area
// between its bands.
Area draw_popup_frame(Ui& ui, const Area& box, std::string_view title);

// Draws a box of a screen, a gold edge, and returns the area inside its margin.
Area draw_box(Ui& ui, const Area& area);

// The same box for text: it starts where the text of a list's rows does.
Area draw_text_box(Ui& ui, const Area& area);

// The box a screen's commands stand in, one under the other. They fill it from edge to edge: their
// lines part it, and the last one's lies on its edge.
class CommandBox {
public:
    // Draws the box over `area` for `count` commands.
    CommandBox(Ui& ui, const Area& area, int count);

    // Returns the height a box of `count` commands takes.
    static float height(int count);

    // Returns the next command's row.
    Area row() { return m_left.cut_top(m_high); }

private:
    Area m_left;
    float m_high;
};

// Draws a box's heading and a line under it, as the game does. One with a count at its right stands
// at the left, as does one with `align` LEFT. Returns what is left of `area` below it.
Area draw_heading(
    Ui& ui,
    Area area,
    std::string_view label,
    std::string_view count = {},
    Align align = Align::CENTRE
);

}  // namespace openrac::mpui::front
