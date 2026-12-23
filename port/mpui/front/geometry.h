// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Points, rectangles and colours of the online front end. Its picture is 448 units high whatever
// the window; its width follows the window's shape, 597 units at 4:3 and 796 at 16:9, so a unit is
// as wide as it is high.

#pragma once

#include <algorithm>
#include <cstdint>

namespace openrac::mpui::front {

// The picture's height in units: the game's own 448 lines.
inline constexpr float kPictureHeight = 448.0f;
// The narrowest and the widest layouts, 4:3 and 16:9. A wider window keeps the 16:9 layout centred.
inline constexpr float kNarrowWidth = kPictureHeight * 4.0f / 3.0f;
inline constexpr float kWideWidth = kPictureHeight * 16.0f / 9.0f;

// A point of the picture.
struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

// A rectangle of the picture: its top left corner and its size.
struct Area {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    // Returns the right and bottom edges, and the middle.
    float right() const { return x + w; }

    float bottom() const { return y + h; }

    float middle_x() const { return x + w * 0.5f; }

    float middle_y() const { return y + h * 0.5f; }

    // Adjacent rows share an edge, never a hit.
    bool contains(Point p) const { return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h; }

    // Returns the rectangle with `dx` taken off both sides and `dy` off the top and the bottom.
    Area inset(float dx, float dy) const { return {x + dx, y + dy, w - 2.0f * dx, h - 2.0f * dy}; }

    // Cuts a strip off one edge and returns it; what is left stays in this rectangle.
    Area cut_top(float size) {
        const Area out{x, y, w, size};
        y += size;
        h -= size;
        return out;
    }

    Area cut_bottom(float size) {
        h -= size;
        return {x, y + h, w, size};
    }

    Area cut_left(float size) {
        const Area out{x, y, size, h};
        x += size;
        w -= size;
        return out;
    }

    Area cut_right(float size) {
        w -= size;
        return {x + w, y, size, h};
    }
};

// Returns the part both rectangles cover (empty when they do not meet).
inline Area intersect(const Area& a, const Area& b) {
    const float x = std::max(a.x, b.x);
    const float y = std::max(a.y, b.y);
    return {
        x,
        y,
        std::max(0.0f, std::min(a.right(), b.right()) - x),
        std::max(0.0f, std::min(a.bottom(), b.bottom()) - y)
    };
}

// A colour with a separate opacity, from 0 to 1.
struct Colour {
    std::uint8_t r = 255;
    std::uint8_t g = 255;
    std::uint8_t b = 255;
    float a = 1.0f;

    // Returns the same colour, its opacity multiplied by `share`.
    constexpr Colour faded(float share) const { return {r, g, b, a * share}; }

    // Returns the same colour at the opacity `alpha`.
    constexpr Colour with_alpha(float alpha) const { return {r, g, b, alpha}; }
};

// Returns the colour `share` of the way from `from` to `to`.
inline Colour mix(Colour from, Colour to, float share) {
    const auto channel = [share](std::uint8_t a, std::uint8_t b) {
        return static_cast<std::uint8_t>(
            static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * share + 0.5f
        );
    };
    return {
        channel(from.r, to.r),
        channel(from.g, to.g),
        channel(from.b, to.b),
        from.a + (to.a - from.a) * share
    };
}

}  // namespace openrac::mpui::front
