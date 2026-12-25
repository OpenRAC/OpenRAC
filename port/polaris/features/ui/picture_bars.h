// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The bars around a picture that does not fill the window, filled with the picture itself: small,
// blurred and dark (the picture_bars setting). Black bars need nothing from here.
//
// Cheap by design: the frame is read once into a copy 64 texels wide, blurred there at most 30
// times a second, and only the bars are drawn into the window, by plain copies.

#pragma once

#include <array>

namespace openrac::renderer::ui::picture_bars {

// A rectangle in pixels, its corner the bottom left as polaris/gpu counts.
struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// A framebuffer shown in the window: its size, its box there, and whether its first row is the top
// (`flip`) rather than the bottom.
struct Shown {
    unsigned framebuffer = 0;
    int width = 0;
    int height = 0;
    int window_width = 0;
    int window_height = 0;
    Rect box;
    bool flip = false;
};

// The part of the window a bar covers, and the part of the blurred picture that fills it.
struct Bar {
    Rect from;
    Rect to;
};

// The bars around a box: `count` of `bars` are used.
struct Bars {
    std::array<Bar, 4> bars{};
    int count = 0;
};

// Returns the bars around `box` in a window of `window_width` x `window_height`: left and right as
// tall as the window, then below and above the box. Each shows its part of a picture of
// `picture_width` x `picture_height` enlarged from the box's middle until it covers the window.
Bars around(
    const Rect& box, int window_width, int window_height, int picture_width, int picture_height
);

// Blurs `shown`'s framebuffer for its bars, before the picture is copied into the window. Does
// nothing for a picture that fills the window.
void prepare(const Shown& shown);

// Fills `shown`'s bars in the window with what prepare() made, after the picture's copy.
void draw(const Shown& shown);

// Frees the GPU objects (the device is open); the next prepare() makes them again.
void release();

}  // namespace openrac::renderer::ui::picture_bars
