// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's Panorama projection: the lens it asks for, and where its points come from.
#include <cmath>

#include "polaris/features/ui/photo_projection.h"
#include "tests/check.h"

namespace {
using namespace openrac::renderer::ui::photo_projection;

// The lens for a field gives that field back.
void test_lens_round_trip() {
    // Half fields from a long lens to a very wide one, in radians.
    for (const float half : {0.1f, 0.5f, 1.0f, 1.22f}) {
        CHECK(std::abs(half_field(flat_tangent(half)) - half) < 1e-4f);
    }
}

// The middle stays put, the corners land inside the flat picture, and equal steps across the
// panorama are equal angles.
void test_points() {
    const float half = 1.1f;
    const float tangent = flat_tangent(half);
    const auto middle = flat_point({0.5f, 0.5f}, tangent);
    const auto corner = flat_point({1.0f, 1.0f}, tangent);

    CHECK(std::abs(middle[0] - 0.5f) < 1e-5f && std::abs(middle[1] - 0.5f) < 1e-5f);
    CHECK(corner[0] <= 1.0f && corner[0] > 0.9f);
    CHECK(std::abs(corner[1] - 1.0f) < 1e-3f);

    // A quarter of the picture from the middle is half of the half field.
    const float across = flat_point({0.75f, 0.5f}, tangent)[0] * 2.0f - 1.0f;

    CHECK(std::abs(std::atan(across * tangent) - half * 0.5f) < 1e-3f);
}
}  // namespace

int main() {
    test_lens_round_trip();
    test_points();
    return openrac::test::result();
}
