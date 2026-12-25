// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Converts an SDK-supplied frame to the existing preview transform; it contains no calibration values.
#pragma once
#include "openrac/openrac_mod.h"
#include "polaris/features/scene/pickup_preview.h"

namespace openrac::scene {
// Converts offsets, degrees, scale and flags without choosing a game, source item or display path.
inline pickup_preview::Adjustment visual_frame(const openrac_visual_frame& frame) {
    return {
        {frame.x,
         frame.y,
         frame.scale,
         frame.pitch,
         frame.yaw,
         frame.roll,
         (frame.flags & OPENRAC_VISUAL_SPIN) != 0,
         frame.pivot[0],
         frame.pivot[1],
         frame.pivot[2],
         (frame.flags & OPENRAC_VISUAL_PIVOT) != 0},
        frame.z
    };
}
}  // namespace openrac::scene
