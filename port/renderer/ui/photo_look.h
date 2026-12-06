// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's look: the picture in the window changed as a camera and a photo editor would
// (exposure, colour, filters, a lens blur, light, a crop and a frame), with renderer/gl/gl.h's
// calls, so it runs on an OpenGL window and on the Vulkan renderer's alike. The game's picture is
// copied, then drawn back through one shader. Nothing of the game changes: only the window.
//
// Its GL objects are made at the first use and freed by release(), while the context is current.

#pragma once

#include <array>

namespace openrac::renderer::ui::photo_look {

// The look's settings. Each is neutral at its default: a Look{} changes nothing.
struct Look {
    float exposure = 0.0f;     // stops: +1 twice as bright
    float contrast = 0.0f;     // -1 to 1
    float highlights = 0.0f;   // -1 to 1: the bright tones
    float shadows = 0.0f;      // -1 to 1: the dark tones
    float saturation = 0.0f;   // -1 (grey) to 1
    float temperature = 0.0f;  // -1 (blue) to 1 (orange)
    float tint = 0.0f;         // -1 (green) to 1 (magenta)
    // The filter: a colour matrix by rows, a colour added, how grey, the lifted blacks, posterize
    // steps (0 none), and how much of it is mixed in (0 none).
    std::array<float, 9> filter_matrix{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<float, 3> filter_add{};
    float filter_grey = 0.0f;
    float filter_fade = 0.0f;
    float filter_posterize = 0.0f;
    float filter_strength = 0.0f;
    float isolate_hue = -1.0f;   // the hue kept (0 to 1), the rest grey; below 0 off
    float vignette = 0.0f;       // 0 to 1
    float grain = 0.0f;          // 0 to 1
    float sharpen = 0.0f;        // 0 to 1
    float aberration = 0.0f;     // 0 to 1: colours split at the edges
    int blur = 0;                // 0 off, 1 tilt-shift (a sharp band), 2 round (a sharp circle)
    float blur_strength = 0.5f;  // 0 to 1
    float focus_size = 0.15f;    // the sharp band's or circle's half size, a share of the height
    std::array<float, 2> focus{0.5f, 0.5f};  // the sharp point, picture units from the bottom left
    float shade = 0.0f;                      // -1 to 1: the dark tones lifted or deepened
    float light = 0.0f;                      // -1 to 1: the light's strength on the bright tones
    std::array<float, 3> light_colour{1, 1, 1};  // the light's colour (white: the game's)
    float light_angle = 0.0f;     // radians: where the wash comes from, 0 the right, turning up
    float wash = 0.0f;            // 0 to 1: a soft light from that side
    float glow = 0.0f;            // 0 to 1: the bright parts spread
    std::array<float, 4> bars{};  // left, right, bottom, top: share of the picture cut
    float border = 0.0f;          // the frame's width, a share of the picture's height
    std::array<float, 3> border_colour{1, 1, 1};
    float seed = 0.0f;  // the grain's pattern
};

// Says whether `look` changes nothing (no pass is drawn then).
bool neutral(const Look& look);

// Draws the window's box (`x`, `y` from its bottom left, `width` x `height`, framebuffer pixels)
// of the default framebuffer, `window_width` x `window_height`, back through `look`.
void apply(
    int window_width, int window_height, int x, int y, int width, int height, const Look& look
);

void release();

}  // namespace openrac::renderer::ui::photo_look
