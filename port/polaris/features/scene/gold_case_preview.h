// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How the port frames a gold weapon (RAC1 classes 0x5B0 to 0x5B9) in its case: the cases found
// this frame, and one approved setting per shown class (gold_case_defaults.inc), fixed in code.
#pragma once
#include <vector>

#include "pickup_preview.h"

namespace openrac::scene::gold_case_preview {
using Adjustment = pickup_preview::Adjustment;

// One gold weapon in its case, as found this frame.
struct Case {
    std::uint32_t address;    // The moby's address in game memory.
    int source, display;      // The moby's own class, and the class whose model is shown.
    renderer::Vec3 position;  // Where the model is anchored, in game units.
    renderer::Mat4 anchor;    // The case's pose the model is placed in.
};

// The gold weapon cases of the current frame; refilled each frame by the frontend.
inline std::vector<Case> cases;

// True for a gold weapon class (0x5B0 to 0x5B9).
inline bool source(int id) {
    return id >= 0x5B0 && id < 0x5BA;
}

// Returns the approved setting of shown class `id`; any other holds still with no change.
inline Adjustment defaults(int id = 0) {
    // Each case is one class's approved setting.
    switch (id) {
#include "gold_case_defaults.inc"
        default:
            Adjustment a;

            a.model.spin = false;
            return a;
    }
}

// Returns the setting of shown class `id`.
inline Adjustment get(int id) {
    return defaults(id);
}
}  // namespace openrac::scene::gold_case_preview
