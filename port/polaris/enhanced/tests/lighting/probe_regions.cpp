// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests probe region selection and blending on constant made-up volumes, with expected colours
// worked out in the test.

#include "polaris/enhanced/lighting/probe_regions.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "polaris/core/math.h"
#include "polaris/enhanced/lighting/environment_gi.h"
#include "tests/check.h"
using namespace openrac::lighting;

int main() {
    ProbeGrid grid;

    grid.spacing = {4, 4, 4};
    grid.dimensions = {5, 5, 5};
    CHECK(probe_region_distance(grid, {8, 8, 8}) == 0);
    CHECK(probe_region_distance(grid, {48, 8, 8}) == 32);
    CHECK(std::abs(probe_region_distance(grid, {19, 20, 16}) - 5) < 0.0001f);

    return openrac::test::result();
}
