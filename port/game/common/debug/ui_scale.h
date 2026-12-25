// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How large the debug overlay's text and rows are drawn, against their size on a 1080p desktop.

#pragma once

#include <algorithm>
#include <cmath>

namespace openrac::frontend::debug_overlay {

// display_scale and pixel_density as SDL gives them for the window (SDL_GetWindowDisplayScale,
// SDL_GetWindowPixelDensity); display_height the display's height in window units (its current
// mode's h), 0 when unknown. The system's own content scale (Windows at 150 %, a phone's density)
// counts everywhere; on a desktop the display's height over 1080, a quarter at a time, counts as
// well, so that a 4K display left at 100 % still gets twice the size. 1 at 1080p. The player's
// Menu size (menu_size, percent of that) scales it on top.
inline float ui_scale(
    float display_scale, float pixel_density, int display_height, bool desktop, int menu_size = 100
) {
    // The system's content scale; 1 when SDL gave no scale or density.
    float scale =
        display_scale > 0.0f && pixel_density > 0.0f ? display_scale / pixel_density : 1.0f;

    // A desktop's display counts by its height over 1080, rounded down to a quarter; a phone's not.
    if (desktop && display_height > 0) {
        scale =
            std::max(scale, std::floor(static_cast<float>(display_height) / 1080.0f * 4.0f) / 4.0f);
    }

    // The player's Menu size (settings' menu_size, percent) on top.
    return std::clamp(
        std::clamp(scale, 1.0f, 4.0f) * static_cast<float>(menu_size) / 100.0f, 0.5f, 8.0f
    );
}

// Returns the scale of a screen that fills its window (debug/compile_screen.cpp), for a window of
// `width` by `height`. It follows the window alone, so that the screen has the same shape at every
// size, and is never under `least` but where the texts would not fit.
inline float full_screen_scale(float width, float height, float least) {
    // The window's sides at a scale of 1: the least that holds the texts, and the usual height.
    constexpr float kLeastWidth = 460.0f;
    constexpr float kLeastHeight = 300.0f;
    constexpr float kHeight = 600.0f;
    const float wanted = std::max(height / kHeight, std::min(least, height / kLeastHeight));

    return std::clamp(std::min(wanted, width / kLeastWidth), 0.5f, 5.0f);
}

}  // namespace openrac::frontend::debug_overlay
