// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Local mean/spread decoding and hardware-filterable runtime moment conversion.

#pragma once
#include "polaris/enhanced/lighting/probes.h"

namespace openrac::lighting {
// Reads finite local ranges without relying on host alignment or byte order.
std::array<float, 4> probe_depth_parameters(const ProbeVolume& volume, std::size_t probe);
// Verifies the scalar payload and FP32 decoding ranges before runtime activation.
void validate_probe_depth(const ProbeVolume& volume);
// Expands normalized mean/spread in GPU atlas order; preserves the stable manual-filter representation.
std::vector<Float2> decode_probe_depth(const ProbeVolume& volume);
// Filterable moments relative to the probe's local depth offset and scale. Output parameters
// contain the offset, inverse scale, scale (for diagnostics) and a reserved zero.
std::vector<Float2> decode_probe_depth_local_moment_atlas(
    const ProbeVolume& volume, std::span<std::array<float, 4>> parameters
);
// Converts one normalized texel to world moments for offline tools, before directional filtering.
Float2 probe_depth_moments(Float2 encoded, const std::array<float, 4>& parameters);

// Offline conservative visibility cutoffs for the 7x7 bilinear footprints of an 8x8 tile.
// A receiver behind the cutoff contributes less than 0.0001 visibility.
struct ProbeOcclusionBounds {
    std::array<float, 49> distances{};
    float nearest = 0;
    float farthest = 0;
};

std::vector<ProbeOcclusionBounds> bake_probe_occlusion_bounds(const ProbeVolume& volume);
bool probe_box_occluded(
    const ProbeOcclusionBounds& bounds, Float3 probe, Float3 lower, Float3 upper
);
}  // namespace openrac::lighting
