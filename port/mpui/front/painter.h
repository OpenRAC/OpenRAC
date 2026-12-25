// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws the front end's shapes and text on a Canvas: filled areas, soft-edged lines, panels with
// cut corners, shadowed text that is aligned, shortened or wrapped to its area. A screen's opacity
// and its slide while it opens apply to everything drawn between push() and pop().

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mpui/front/canvas.h"

namespace openrac::mpui::front {

// Where a text sits in its area, across.
enum class Align : std::uint8_t {
    LEFT,
    CENTRE,
    RIGHT,
};

// The corners of an area that are cut off.
enum Cut : std::uint8_t {
    CUT_NONE = 0,
    CUT_TOP_LEFT = 1,
    CUT_TOP_RIGHT = 2,
    CUT_BOTTOM_RIGHT = 4,
    CUT_BOTTOM_LEFT = 8,
    CUT_ALL = 15,
};

// Draws on one canvas for one frame.
class Painter {
public:
    explicit Painter(Canvas& canvas) : m_canvas(canvas) {}

    // Returns the picture, in units.
    Area picture() const { return {0.0f, 0.0f, m_canvas.width(), kPictureHeight}; }

    // Draws what follows at `alpha` of its opacity, moved by (`dx`, `dy`), until pop().
    void push(float alpha, float dx, float dy);
    void pop();

    // Cuts what follows to `area` (inside the clip in force), until unclip().
    void clip(const Area& area);
    void unclip();

    // Fills `area`; the second form shades it from the top's colour to the bottom's, the third
    // from the left's to the right's.
    void fill(const Area& area, Colour colour);
    void fill_down(const Area& area, Colour top, Colour bottom);
    void fill_across(const Area& area, Colour left, Colour right);

    // Fills the convex outline `points`.
    void shape(std::span<const Point> points, Colour colour);

    // Draws a line `width` units wide through `points`, its slanted edges softened.
    void line(std::span<const Point> points, float width, Colour colour, bool closed);

    // Draws `area` as a panel: its field, its edge, and the corners `cut` cut off by `size`.
    void panel(const Area& area, Colour field, Colour edge, std::uint8_t cut, float size);

    // Draws the edge of `area` inside it: four bars, as the game's panels have.
    void outline(const Area& area, Colour colour);

    // Draws the line under the row `row`.
    void rule(const Area& row);

    // Draws the game's own menu shape `id` in the pose `pose`, each corner where `where` puts it.
    // Returns false while the game has not loaded it.
    bool menu_shape(int id, float pose, Colour colour, const std::function<Point(Point)>& where) {
        return m_canvas.shape(id, pose, shade(colour), [&](Point p) { return place(where(p)); });
    }

    // Draws a filled circle.
    void dot(Point centre, float radius, Colour colour);

    // Returns how wide `text` prints.
    float width(std::string_view text, TextStyle style) const {
        return m_canvas.text_width(text, style);
    }

    // Splits `text` into the lines that print within `width`, as wrapped() does.
    std::vector<std::string> wrap(std::string_view text, TextStyle style, float width) const;

    // Prints `text` on one line in the middle of `area`'s height: narrower, then smaller to fit its
    // width, and shortened with "..." when that is not enough.
    // Returns the width printed.
    float text(
        const Area& area,
        std::string_view text,
        TextStyle style,
        Colour colour,
        Align align = Align::LEFT
    );

    // Prints `text` on as many lines as it needs, `pitch` apart, from the top of `area`; smaller when
    // they do not all fit, and then as many as do. Returns the height used.
    float wrapped(
        const Area& area,
        std::string_view text,
        TextStyle style,
        Colour colour,
        float pitch,
        Align align = Align::LEFT
    );

    // Draws `icon` in the middle of `area`, `size` units square.
    void icon(Icon icon, const Area& area, float size, Colour colour);

    // Draws `picture` so that it covers `area`, or a quiet field while it is not there.
    void picture(const Picture& picture, const Area& area, Colour colour);

private:
    // One push() in force.
    struct Layer {
        float alpha = 1.0f;
        float dx = 0.0f;
        float dy = 0.0f;
    };

    // Returns `p` and `c` with the layers in force applied.
    Point place(Point p) const { return {p.x + m_layer.dx, p.y + m_layer.dy}; }

    Colour shade(Colour c) const { return c.faded(m_layer.alpha); }

    // Fills `area` with a colour at each corner: the top's left and right, then the bottom's.
    void fill_corners(const Area& area, const std::array<Colour, 4>& corners);

    // Hands the canvas the innermost clip.
    void apply_clip();

    Canvas& m_canvas;
    Layer m_layer;
    std::vector<Layer> m_layers;
    std::vector<Area> m_clips;
};

// Returns how much of a line `room` wide its second text gets: `second`, what it wants, unless the
// first, which wants `first`, would keep less than half.
float second_width(float first, float second, float room);

// Splits `text` into the lines that print within `width` units, breaking at spaces and at '\n',
// and inside a word only when the word alone is wider.
std::vector<std::string> wrap_lines(
    const Canvas& canvas, std::string_view text, TextStyle style, float width
);

}  // namespace openrac::mpui::front
