// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shoulder tabs for the key prompts' tests (game/common/key_prompts.h): in a font of the test's own
// with a grey palette (entry i is grey i), the L1, L2, R1 and R2 cells get a tab shaded along x and
// y, each with a bright letter of its own, as the game's are.

#pragma once

#include <cstdint>

// Draws the four shoulder tabs into `font`, a 256 x 256 grid of one-byte palette indices.
inline void draw_tabs(std::uint8_t* font) {
    // The tabs L1, L2, R1 and R2, side by side.
    for (int t = 0; t < 4; ++t) {
        // Each tab is 16 rows of 24 columns.
        for (int y = 0; y < 16; ++y) {
            // One cell of the tab.
            for (int x = 0; x < 24; ++x) {
                // A grey from 60 that grows brighter to the right and down.
                std::uint8_t v = static_cast<std::uint8_t>(60 + 2 * x + 3 * y);

                // Each tab's letter: a stroke at its own column and one row all four share.
                if ((x == 6 + 3 * t && y >= 4 && y <= 11) || (y == 7 && x >= 5 && x <= 8)) {
                    v = 250;
                }

                // The tabs sit side by side from (96, 96), 24 columns apart.
                font[(96 + y) * 256 + 96 + 24 * t + x] = v;
            }
        }
    }
}
