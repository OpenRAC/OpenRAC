// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The early lighting pass's quality, Normal or High, with its keys in the settings file and its
// names in the menu. The renderer's frame carries it (renderer.h); the player's settings keep it
// (game/common/settings.h).

#pragma once

namespace openrac::renderer {
// The early lighting pass's quality setting.
enum class EarlyLightingQuality {
    Normal,
    High,
    Count
};
// Keys in the settings file and names in the menu, in enum order.
inline constexpr const char* kEarlyLightingQualityKeys[] = {"normal", "high"};
inline constexpr const char* kEarlyLightingQualityNames[] = {"Normal", "High"};
}  // namespace openrac::renderer
