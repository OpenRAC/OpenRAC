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

// Moves out by `distance` (clip space) the items of one placement, each two triangles from its
// vertex in `first`: those that overlap are one element.
void move_hud_items(
    std::span<const std::uint32_t> first, std::vector<DirectVertex>& vertices, float distance
);

}  // namespace openrac::renderer
