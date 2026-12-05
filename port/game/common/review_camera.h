// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once
#include <array>
#include <optional>

namespace openrac::frontend::debug_overlay {
// Queue a saved review view on the window thread; render jobs receive the owned camera pose.
void place_review_camera(
    int level,
    std::array<float, 3> position,
    std::array<float, 3> forward,
    std::optional<int> lighting = std::nullopt
);
// Return controls and viewpoint to the game after a review shot.
void release_review_camera();
}  // namespace openrac::frontend::debug_overlay
