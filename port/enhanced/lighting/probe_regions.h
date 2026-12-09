// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe regions: the selector that picks the dense probe grids near the camera each frame, and
// sampling that blends the grids a receiver falls in.

#pragma once
#include "enhanced/lighting/probes.h"

namespace openrac::lighting {
// Maximum dense contributors per receiver, mirrored by the shared probe and debug shaders.
inline constexpr unsigned kDenseProbeSlots = 3;

// One dense slot and the region it holds.
struct ProbeRegionSlot {
    int region = -1;   // Region index; -1 for none.
    float weight = 0;  // Fade weight, 0 to 1.
};

// Visible boxes rank before offscreen boxes, then by camera distance with
// resident hysteresis. Camera distance is measured to each nominal volume box. A slot is never
// reused while its previous region still contributes light.
class ProbeRegionSelector {
public:
    // Region in each dense slot.
    std::array<ProbeRegionSlot, kDenseProbeSlots> slots{};
    // Full-weight distance, fade-out distance, fade time in seconds, and the distance a new region
    // must win by.
    float full_distance = 32;
    float fade_distance = 96;
    float fade_seconds = 0.5f;
    float hysteresis = 8;
    // Picks the regions nearest `camera` for the slots and fades them over `seconds`; regions
    // outside `world_to_clip`, when given, lose their place.
    void update(
        std::span<const ProbeGrid> regions,
        Float3 camera,
        float seconds,
        const std::array<float, 16>* world_to_clip = nullptr
    );
};

// Returns the distance from `point` to the grid's box; 0 inside.
float probe_region_distance(const ProbeGrid& grid, Float3 point);
// Conservative AABB/GL clip-frustum intersection; column-major, including
// near/far for reversed depth. Missing/invalid camera matrices use distance only.
bool probe_region_in_frustum(const ProbeGrid& grid, const std::array<float, 16>& world_to_clip);

// A dense volume and its weight at a receiver.
struct WeightedProbeRegion {
    const ProbeVolume* volume = nullptr;  // The volume; owned by the caller.
    float weight = 0;                     // Its weight.
};

// Receiver offsets shared by reference sampling and offline reflection captures.
struct ProbeReceiverBias {
    float normal = 0.02f;  // Offset along the normal.
    Float3 view{};         // Offset towards the eye.
};

// Actual field contributions after validity, boundary fading and sparse fallback.
struct ProbeRegionSupport {
    float dense = 0;   // Weight from dense regions.
    float sparse = 0;  // Weight from the sparse volume.
};

// Order-independent overlap of up to three locals, with a sparse fallback.
std::optional<ProbeSample> sample_probe_regions(
    const ProbeVolume& coarse,
    std::span<const WeightedProbeRegion> regions,
    Float3 position,
    Float3 normal,
    ProbeReceiverBias bias = {},
    ProbeRegionSupport* support = nullptr
);
}  // namespace openrac::lighting
