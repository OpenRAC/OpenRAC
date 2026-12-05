// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "common/json.h"
#include "enhanced/lighting/probes.h"

namespace openrac::lighting {

inline constexpr unsigned kGiHintFitVersion = 2;

struct GiHintSample {
    Float3 position;
    Float3 normal;
};

struct GiHintFit {
    json::Value request;
    std::optional<ProbeGrid> grid;
    std::filesystem::path asset;
    std::vector<GiHintSample> samples;
    unsigned inferred_wall_samples = 0;
    std::string issue;
    std::optional<Float3> issue_position;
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
