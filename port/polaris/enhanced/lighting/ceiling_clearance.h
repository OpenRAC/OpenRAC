// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Clearance along a ceiling fixture's travel axis in the offline baker.
#pragma once

#include <vector>

#include "polaris/enhanced/lighting/bake.h"

namespace openrac::lighting::bake_detail {
struct Scene;

// The surface intervals are sorted along the normal of the fixture.
struct FixtureClearanceField {
    struct Interval {
        float first;
        float last;
    };

    std::vector<Interval> surfaces;
    [[nodiscard]] float first_clear(float offset, float min_clearance) const;
};

FixtureClearanceField fixture_clearance_field(
    const Scene& scene,
    const BakeAreaEmitter& fixture,
    float clearance,
    FixtureClearanceField::Interval travel
);

std::vector<Float3> authored_warnings(const Scene& acceleration, float clearance);
}  // namespace openrac::lighting::bake_detail
