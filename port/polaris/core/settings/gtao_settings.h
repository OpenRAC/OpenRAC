// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The settings of the ambient occlusion pass (polaris/enhanced/renderer/gtao.h): the frame carries them
// (FrameInput::gtao_settings), the player's settings keep them (game/common/settings.h). The
// renderer owns the type so that neither it nor the settings include polaris/enhanced/.

#pragma once

namespace openrac::renderer {

// How carefully the horizons are searched. Low: two directions and four samples a side, a third
// of Performance's depth samples, for weak GPUs. Performance and Quality use the settings'
// directions and steps, with three silhouette-refinement steps or seven.
enum class GtaoQuality {
    Low,
    Performance,
    Quality
};

// Low's fixed search: directions, and samples on each side of one.
inline constexpr int kGtaoLowSlices = 2;
inline constexpr int kGtaoLowSteps = 4;

// The ambient occlusion's settings, with the defaults the player's settings start from
// (docs/port/SETTINGS.md, the `gtao_*` keys).
struct GtaoSettings {
    GtaoQuality quality = GtaoQuality::Performance;
    int slices = 4;               // Horizon-search directions.
    int steps = 6;                // samples on each side of a slice
    bool half_resolution = true;  // Evaluated at half size and upsampled along edges.
    bool hi_z = false;            // Optional hierarchical depth for distant horizon samples.
    float radius = 1.25f;         // Occlusion radius, in scene units.
    float strength = 1.0f;        // multiplier of occlusion; zero leaves the picture unchanged
};

}  // namespace openrac::renderer
