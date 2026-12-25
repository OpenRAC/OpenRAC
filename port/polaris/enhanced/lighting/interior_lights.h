// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounded offline lighting sources inferred from labelled interior floor samples.

#pragma once

#include <span>

#include "common/result.h"
#include "polaris/enhanced/lighting/bake.h"
#include "polaris/enhanced/lighting/ceiling_light_settings.h"

namespace openrac::lighting {

// Maximum ceiling source budget accepted for one connected interior region.
inline constexpr unsigned kMaximumInteriorLightsPerRegion = 128;

// Maximum ceiling light locations accepted across one level (each may have two hemispheres).
inline constexpr unsigned kMaximumInteriorLightsPerLevel = 1024;

// A supported floor position carrying an approximate linear lighting mood.
struct InteriorLightSeed {
    Float3 position{};    // Walkable floor position, with Z as height.
    Float3 colour{};      // Nonnegative linear brightness and colour reference.
    unsigned region = 0;  // Connected component, shared only by agreeing transition labels.
    Float3 up{0, 0, 1};   // Unit deck normal used for local ceiling and enclosure queries.
    std::optional<CeilingLightSettings> ceiling{};  // Overrides the level's ceiling defaults.
    bool authored_anchor = false;  // Explicit placement intent without automatic room inference.
};

// Conservative artistic controls; limits apply per source rather than per colour channel.
struct InteriorLightSettings : CeilingLightSettings {
    float emitter_boost = 2;   // Maximum multiplier for existing emission, preserving hue.
    float emission_limit = 4;  // Maximum boosted surface radiance; brighter originals stay intact.
    float point_limit = 64;    // Maximum boosted point radiant intensity.
    unsigned max_lights = kMaximumInteriorLightsPerLevel;  // Total generated source limit.
    unsigned max_per_region =
        kMaximumInteriorLightsPerRegion;  // Generated source limit for one connected region.
};

// Source diagnostics owned by the caller; no generated geometry is added to the scene.
struct InteriorLightReport {
    std::vector<BakeAreaEmitter>
        lights;  // Accepted downward sources, in deterministic placement order.
    std::vector<CeilingLightSettings> ceiling;  // Resolved per-source placement and light tuning.
    std::vector<Float3> receiver_up;  // Local floor normals for existing irradiance estimates.
    std::vector<Float3> receivers;    // Floor reference positions corresponding to each source.
    std::vector<Float3> targets;   // Approximate desired floor irradiance, before existing sources.
    std::vector<Float3> existing;  // Estimated direct irradiance after existing-emitter boosts.
    std::size_t boosted_surfaces = 0;    // Existing emissive triangles changed.
    std::size_t boosted_points = 0;      // Existing finite point sources changed.
    std::size_t capped = 0;              // Sources whose requested brightness exceeded a limit.
    std::size_t rejected = 0;            // Seeds lacking enclosure, ceiling or rectangle clearance.
    std::size_t clearance_rejected = 0;  // Fitted rectangles that did not clear the room.
    std::vector<Float3> authored_clearance_warnings;  // Authored positions retained in the bake.
    std::size_t budget_skipped = 0;                   // Seeds outside source count budgets.
};

// Checks the shared authoring ranges, throwing on an invalid ceiling configuration.
void validate_ceiling_light_settings(const CeilingLightSettings& settings);

// Reports authored fixtures too close to bake geometry without moving them.
std::vector<Float3> authored_ceiling_clearance_warnings(const BakeScene& scene, float clearance);

// Adds ceiling sources and bounded existing-emitter boosts, reporting invalid inputs as an error.
// Geometry and authored colours remain unchanged. The scene must have no active bake workers.
[[nodiscard]] Result<InteriorLightReport> prepare_interior_lighting(
    BakeScene& scene,
    std::span<const InteriorLightSeed> seeds,
    const InteriorLightSettings& settings = {},
    bake_detail::EmissionAverageCache* emission_cache = nullptr,
    BakeThreadPool* pool = nullptr
);

}  // namespace openrac::lighting
