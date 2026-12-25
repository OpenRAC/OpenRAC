// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Seam-aware GGX reflection filtering and the matching split-sum BRDF integral.

#pragma once
#include <memory>

#include "polaris/enhanced/lighting/environment.h"

namespace openrac::lighting {
struct EnvironmentFilterPlan;
// Shared seam-aware sample addresses and weights, bounded to a modest working allocation.
std::shared_ptr<const EnvironmentFilterPlan> prepare_environment_filter(
    const EnvironmentAsset& asset, unsigned samples
);
// Fills retained GGX levels from six full-resolution HDR faces, omitting the sharpest source mip.
void filter_environment(
    EnvironmentAsset& asset,
    unsigned probe,
    std::span<const Float3> faces,
    unsigned samples,
    const EnvironmentFilterPlan* plan = nullptr
);
// Store the shared GGX/height-correlated Smith lookup below the face atlas.
void integrate_environment_brdf(EnvironmentAsset& asset, unsigned samples);
}  // namespace openrac::lighting
