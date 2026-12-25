// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Portable offline integration kernel; no Embree or platform-specific vector types.

#pragma once

#include <array>
#include <span>

#include "polaris/enhanced/lighting/bake.h"

namespace openrac::lighting::bake_detail {

// Independent texels occupy lanes; each lane retains the original ray and subtexel order.
inline constexpr std::size_t kIntegrationLanes = 4;
// Directions per texel.
inline constexpr std::size_t kIntegrationDirections =
    std::size_t{kProbeTexelSamplesPerAxis} * kProbeTexelSamplesPerAxis;

// Structure-of-arrays footprint lets ordinary C++ loops vectorise across texels.
struct DirectionBlock {
    // One coordinate per direction and lane.
    using Component = std::array<std::array<float, kIntegrationLanes>, kIntegrationDirections>;
    // Direction parts.
    Component x{};
    Component y{};
    Component z{};
};

// One accepted primary hit, including its unbounded transport and capped visibility distance.
struct RaySample {
    // Ray direction, and the radiance it found.
    Float3 direction;
    Float3 radiance;
    float distance;  // Hit distance, capped for visibility.
};

// Explicit emitter estimate shared by the same texel footprints as traced radiance.
struct EmissionSample {
    // Direction to the emitter, and its radiance over the density.
    Float3 direction{};
    Float3 radiance_weight{};
    double pdf = 0;      // Full solid-angle density, including emitter selection.
    bool delta = false;  // True when a direction sample cannot reach this light sample.
};

// Linear irradiance and normalised distance moments for one texel.
struct IntegratedSample {
    Float3 irradiance{};  // Linear irradiance.
    Float2 moments{};     // Mean distance and mean squared distance.
};

// Requires nonempty rays and validated bake settings. Unused tail lanes may have zero directions.
// Exponent 32 uses repeated double-precision squaring; other exponents retain general pow.
[[nodiscard]] std::array<IntegratedSample, kIntegrationLanes> integrate_probe_block(
    const DirectionBlock& directions,
    std::span<const RaySample> rays,
    std::span<const EmissionSample> emission,
    float distance_exponent,
    float max_distance,
    std::size_t lighting_ray_count =
        0  // Zero uses every ray; otherwise the rest are visibility only.
);

// Integrate only distance moments when convergence no longer needs irradiance.
[[nodiscard]] std::array<IntegratedSample, kIntegrationLanes> integrate_probe_visibility_block(
    const DirectionBlock& directions,
    std::span<const RaySample> rays,
    float distance_exponent,
    float max_distance
);

}  // namespace openrac::lighting::bake_detail
