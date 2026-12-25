// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The bloom pass's settings, with their defaults: the player's settings keep them
// (game/common/settings.h) and the enhanced bloom (polaris/enhanced/renderer/bloom.h) draws with them.

#pragma once

namespace openrac::renderer {

// The bloom pass's tuning.
struct BloomSettings {
    bool enabled = false;     // Whether bloom is drawn.
    float strength = 0.780f;  // How much bloom is added.
    float threshold = 0.78f;  // Brightness where bloom starts.
    float knee = 0.27f;       // Soft knee around the threshold, 0 to 1.
    float scatter = 0.90f;    // Spread, 0 to 1.
};

}  // namespace openrac::renderer
