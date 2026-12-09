// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GI coverage hints from a level's profile, fitted to its collision.

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "common/json.h"
#include "enhanced/lighting/probes.h"

namespace openrac::lighting {

// Version of the hint fit; a change makes cached grids stale.
inline constexpr unsigned kGiHintFitVersion = 2;

// A point a fitted hint must light.
struct GiHintSample {
    Float3 position;  // Point in world space.
    Float3 normal;    // Its normal.
};

// One GI hint from the profile and its fitted grid.
struct GiHintFit {
    json::Value request;                   // The hint as written.
    std::optional<ProbeGrid> grid;         // Fitted grid; unset when the fit failed.
    std::filesystem::path asset;           // File the grid is baked to.
    std::vector<GiHintSample> samples;     // Points it must light.
    unsigned inferred_wall_samples = 0;    // Wall points found by inference instead of rays.
    std::string issue;                     // Why the fit failed; empty when it did not.
    std::optional<Float3> issue_position;  // Where it failed, when known.
};

// Reject malformed profile entries before any cached grid is replaced.
void validate_gi_hints(const json::Value& hints);

// Fit straight shafts against collision and retain the points used to check local GI support.
std::vector<GiHintFit> fit_gi_hints(
    const json::Value& hints,
    const std::filesystem::path& level,
    const ProbeGrid& base,
    std::size_t max_probes,
    std::size_t available_regions
);

}  // namespace openrac::lighting
