// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadows' settings: how far shadows reach, the quality that sets the sun maps' and the hero's
// map sizes, and how the sun's shadow edges are filtered, each with its keys in the settings file
// and its names in the menu. The player's settings keep them (game/common/settings.h).

#pragma once

#include <algorithm>

namespace openrac::renderer {
// How far shadows reach by default, and the range a directional shadow's reach may take.
inline constexpr float kSunShadowDistance = 256.f;
inline constexpr float kFillShadowDistance = 128.f;
inline constexpr float kMinDirectionalShadowDistance = 16.f;
inline constexpr float kMaxDirectionalShadowDistance = 1024.f;
inline constexpr int kDirectionalCascadeSlots = 4;

struct DirectionalShadowCascades {
    int main = kDirectionalCascadeSlots;
    int fill = 0;

    DirectionalShadowCascades bounded() const {
        const int main_count = std::clamp(main, 1, kDirectionalCascadeSlots);

        return {main_count, std::clamp(fill, 0, kDirectionalCascadeSlots - main_count)};
    }

    bool operator==(const DirectionalShadowCascades&) const = default;
};

// Medium halves sun map dimensions; Low quarters them. Ratchet keeps a separate resolution.
enum class ShadowQuality {
    Low,
    Medium,
    High,
    Count
};
// Keys in the settings file and names in the menu, in enum order.
inline constexpr const char* kShadowQualityKeys[] = {"low", "medium", "high"};
inline constexpr const char* kShadowQualityNames[] = {"Low", "Medium", "High"};

// How the sun's shadow edges are filtered where the opaque world is lit. Soft: a wide kernel, and a
// blend between cascades. Fast: four taps and one cascade at a time, for weak GPUs.
enum class ShadowFilter {
    Fast,
    Soft,
    Count
};
// Keys in the settings file and names in the menu, in enum order.
inline constexpr const char* kShadowFilterKeys[] = {"fast", "soft"};
inline constexpr const char* kShadowFilterNames[] = {"Fast", "Soft"};

// Returns what the sun maps' sides are divided by: 4 at Low, 2 at Medium, 1 at High.
constexpr int shadow_resolution_divisor(ShadowQuality quality) {
    // Low quarters the sides and Medium halves them.
    if (quality == ShadowQuality::Low) {
        return 4;
    }

    return quality == ShadowQuality::Medium ? 2 : 1;
}

// Returns the hero's shadow map side in pixels: 256 at Low, 512 otherwise.
constexpr int hero_shadow_resolution(ShadowQuality quality) {
    return quality == ShadowQuality::Low ? 256 : 512;
}
}  // namespace openrac::renderer
