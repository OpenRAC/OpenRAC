// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The review camera: a fixed freecam view a script or a review tool places on a level, for a
// screenshot, then gives back to the game. Implemented in debug/camera.cpp.

#pragma once
#include <array>
#include <optional>

namespace openrac::frontend::debug_overlay {
// Queue a saved review view on the window thread; render jobs receive the owned camera pose.
// `level` is the level the view belongs to; `forward` is where it looks. `lighting` overrides the
// overlay's lighting mode for this review; none keeps the one the last review of the level chose.
void place_review_camera(
    int level,
    std::array<float, 3> position,
    std::array<float, 3> forward,
    std::optional<int> lighting = std::nullopt
);
// Return controls and viewpoint to the game after a review shot.
void release_review_camera();
}  // namespace openrac::frontend::debug_overlay
