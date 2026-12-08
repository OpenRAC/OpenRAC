// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The volumetric light's quality, Off, Medium or High, and the size of its grid of cells over the
// screen at each quality.

#pragma once
#include <algorithm>

namespace openrac::renderer {
// How dense the volumetric light grid is; Off draws none.
enum class VolumetricQuality {
    Off,
    Medium,
    High,
    Count
};
// Keys in the settings file, in enum order.
inline constexpr const char* kVolumetricQualityKeys[] = {"off", "medium", "high"};

// The volume grid's size in cells.
struct VolumetricGrid {
    int width = 0, height = 0, slices = 0;  // Cells across, down and in depth.
};

// Returns the volume grid for `quality` over a `width` x `height` screen; High is the denser.
constexpr VolumetricGrid volumetric_grid(VolumetricQuality quality, int width, int height) {
    // Off and out-of-range qualities, and an empty screen, get no grid.
    if (quality < VolumetricQuality::Medium || quality >= VolumetricQuality::Count || width <= 0
        || height <= 0) {
        return {};
    }

    // High has a cell every 12 pixels, at most 176 x 99, and 120 slices; Medium every 16 pixels, at
    // most 160 x 90, and 96 slices.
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
