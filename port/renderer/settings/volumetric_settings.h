// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once
#include <algorithm>

namespace openrac::renderer {
enum class VolumetricQuality {
    Off,
    Medium,
    High,
    Count
};
inline constexpr const char* kVolumetricQualityKeys[] = {"off", "medium", "high"};

struct VolumetricGrid {
    int width = 0, height = 0, slices = 0;
};

// Quality changes sample density. Medium uses the former High grid.
constexpr VolumetricGrid volumetric_grid(VolumetricQuality quality, int width, int height) {
    if (quality < VolumetricQuality::Medium || quality >= VolumetricQuality::Count || width <= 0
        || height <= 0) {
        return {};
    }

    const bool high = quality == VolumetricQuality::High;
    const int pixels = high ? 12 : 16;
    const int max_width = high ? 176 : 160;
    const int max_height = high ? 99 : 90;

    return {
        std::clamp(1 + (width - 1) / pixels, 1, max_width),
        std::clamp(1 + (height - 1) / pixels, 1, max_height),
        high ? 120 : 96
    };
}
}  // namespace openrac::renderer
