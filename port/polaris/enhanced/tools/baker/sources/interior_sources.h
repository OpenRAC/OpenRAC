// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Optional bake-only sidecar adapter for inferred interior sources.

#pragma once

#include <filesystem>
#include <string>

#include "common/result.h"

namespace openrac::scene {
struct LevelData;
}

namespace openrac::json {
class Value;
}

namespace openrac::lighting {
struct BakeScene;
struct InteriorLightSettings;
struct CeilingLightSettings;
class BakeThreadPool;

namespace bake_detail {
class EmissionAverageCache;
}

// Number of original light sets in a level light bank.
inline constexpr unsigned kInteriorLightSetCount = 16;

// Reads the optional artistic controls shared by authored and prepared interiors.
[[nodiscard]] InteriorLightSettings read_interior_light_settings(const json::Value& values);
[[nodiscard]] CeilingLightSettings read_ceiling_light_settings(
    const json::Value& values, CeilingLightSettings defaults
);

// Applies probe-interiors.json when present and returns a JSON diagnostic report, or an empty string.
// Invalid sidecars return an error. The adapter never changes runtime lighting or source files.
[[nodiscard]] Result<std::string> apply_interior_sources(
    const scene::LevelData& level,
    BakeScene& scene,
    bake_detail::EmissionAverageCache* emission_cache = nullptr,
    BakeThreadPool* pool = nullptr,
    const std::filesystem::path& prepared = {}
);
}  // namespace openrac::lighting
