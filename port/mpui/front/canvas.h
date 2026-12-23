// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the online front end draws on: coloured quads, the game's two fonts, the front end's own
// icons and pictures, and one clip rectangle. A game implements it with its native 2D layer; the
// tests implement it with a recorder.

#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

#include "mpui/front/geometry.h"
#include "mpui/front/icons.h"

namespace openrac::mpui::front {

// The game's fonts.
enum class Font : std::uint8_t {
    WIDE,   // The wide capitals of titles, headings and commands.
    PLAIN,  // The text of rows, chat and descriptions.
};

// How a text is printed.
struct TextStyle {
    Font font = Font::PLAIN;
    float size = 14.0f;   // From the top of a capital to the foot of a "g", in units.
    float across = 1.0f;  // How wide it prints against its own width, below 1 to fit a place.
};

// A picture a screen shows: a map's preview or plan. The binding numbers them.
struct Picture {
    int id = 0;                  // 0 names none.
    float u0 = 0.0f, v0 = 0.0f;  // The part shown, in shares of the picture.
    float u1 = 1.0f, v1 = 1.0f;
    // One of the game's symbols: drawn in half greys, so that a colour lights it fully.
    bool symbol = false;
};

// The surface a frame is drawn on. Used by the game's thread, inside the game's own frame.
class Canvas {
public:
    virtual ~Canvas() = default;

    // Returns the picture's width in units (its height is kPictureHeight).
    virtual float width() const = 0;

    // Returns how many units one pixel of the window covers, for the soft edge of slanted lines.
    virtual float pixel() const = 0;

    // Fills the quad `corners` (in strip order: 0-1-2, 1-2-3), shaded between `colours`.
    virtual void quad(const Point (&corners)[4], const Colour (&colours)[4]) = 0;

    // Returns how wide `text` (UTF-8) prints in `style`.
    virtual float text_width(std::string_view text, TextStyle style) const = 0;

    // Prints `text` (UTF-8) with the top left of its line at `at`.
    virtual void text(Point at, std::string_view text, TextStyle style, Colour colour) = 0;

    // Draws `icon` over `area`.
    virtual void icon(Icon icon, const Area& area, Colour colour) = 0;

    // Draws `picture` over `area`, tinted by `colour`. Returns false when it is not there yet.
    virtual bool picture(const Picture& picture, const Area& area, Colour colour) = 0;

    // Draws the game's own menu shape `id` in the pose `pose`, each corner where `place` puts it
    // (from the shape's middle, in units). Returns false while the shape is not loaded.
    virtual bool shape(
        int id, float pose, Colour colour, const std::function<Point(Point)>& place
    ) = 0;

    // Cuts what is drawn next to `area`; null draws to the whole window.
    virtual void clip(const Area* area) = 0;
};

}  // namespace openrac::mpui::front
