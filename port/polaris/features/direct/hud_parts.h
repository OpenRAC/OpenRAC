// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Moves the HUD out to the sides of a wide target ("HUD: Edges"): what the game drew left or right
// of the picture's middle goes to its side, whole elements at a time.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "polaris/features/direct/direct_draw.h"

namespace openrac::renderer {

// How one HUD side moves (FrameOp::HudSide).
struct HudMove {
    float distance = 0.0f;  // How far out, in clip space; 0 for no move.
    // An element across the middle and past it on both sides (a frame round the screen) is stretched
    // instead: its parts past the middle go out as the rest does.
    bool stretch = false;
    // The line in clip space at which what is drawn parts: left of it goes left and right of it
    // right, each side as one block whose outer edge goes to the picture's edge. Two panels the game
    // draws side by side across the middle, which meet off it (Tabora's driving HUD), go apart whole.
    std::optional<float> split;
};

// Moves out the triangles `draws` put in the frame since vertex `since`, as `side` says.
void move_hud_side(
    std::span<const DirectDraw> draws,
    std::vector<DirectVertex>& vertices,
    std::uint32_t since,
    const HudMove& side
);

// An item of a placement: the first vertex of its two triangles, and its line of text, 0 for none.
struct PlacedItem {
    std::uint32_t first = 0;
    std::uint32_t line = 0;
};

// How the items of one placement move out, all in clip space.
struct HudItemsMove {
    float across = 0.0f;  // How far to the left or right; 0 for no move.
    float down = 0.0f;    // How far up or down; 0 for no move.
    // The middle the elements go out from: the picture's, or a split-screen view's.
    float middle[2] = {0.0f, 0.0f};
    // How far from the middle, across and down, an element's own middle may lie and still stay.
    float band[2] = {56.0f / 256.0f, 56.0f / 256.0f};
};

// Moves out as `move` says the items of one placement: those that overlap, and those of one line of
// text, are one element.
void move_hud_items(
    std::span<const PlacedItem> placed,
    std::vector<DirectVertex>& vertices,
    const HudItemsMove& move
);

}  // namespace openrac::renderer
