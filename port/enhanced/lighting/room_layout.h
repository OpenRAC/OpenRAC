// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounded playable space and an unsigned-distance-field medial graph.

#pragma once
#include "enhanced/lighting/environment_bake.h"

namespace openrac::lighting::bake_detail {
struct Scene;
struct RoomDistanceField;

// Traversal type is independent of lighting-space ownership and capture merging.
enum class RoomLinkKind {
    Walk,
    Jump,
    Swim
};

// A gameplay connection; airborne portions never become artificial solid-floor coverage.
struct RoomLink {
    // Indices into medial_points.
    unsigned from = 0;
    unsigned to = 0;
    float apex = 0;  // Highest point of the collision-checked trajectory, in world Z.
    RoomLinkKind kind = RoomLinkKind::Jump;  // How the player crosses it.
};

// Shared normalised-time trajectory for collision checks and the debug curve.
Float3 room_jump_position(Float3 a, Float3 b, float apex, float t);

// Repair short, continuously supported gaps without treating sampled component IDs as rooms.
std::vector<EnvironmentFloorSample> connected_room_floors(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    EnvironmentPlacementReport* report = nullptr
);

// The floors grouped into rooms, with their medial axis and links.
struct RoomLayout {
    bool medial_water_footprint = false;  // Debug centreline of the authored swimming mask.
    // When present, retain only field nodes reached from these trusted collision-floor sources.
    // Generated swimming anchors are placement evidence, not gameplay entry points.
    std::optional<std::vector<unsigned>> medial_roots;
    std::vector<unsigned> owners;  // Room of each floor.
    std::vector<float> clearance;  // Distance to the nearest wall per floor.
    std::vector<Float2>
        height_bounds;  // Analysis columns: existing exterior bounds or enclosed ceilings.
    std::vector<float> ceilings;          // Confirmed enclosed ceilings; infinity outdoors.
    std::vector<Float3> medial_points;    // Subcell ridge positions on supported floors.
    std::vector<unsigned> medial_owners;  // Room of each medial point.
    std::vector<float>
        medial_display_offsets;         // Optional debug lift per point; floor default 1.25.
    float medial_cell_size = 1;         // Medial cell size in world units.
    unsigned medial_ridge_samples = 0;  // Samples on the ridge.
    std::vector<std::array<unsigned, 2>> medial_edges;  // Indices into medial_points.
    std::vector<unsigned>
        medial_centres;  // Reachable centres of open areas and passage destinations.
    std::vector<unsigned> medial_entrances;  // Field vertices on checked entrance routes.
    std::vector<RoomLink> links;             // Jump and swim links between rooms.
    // Rebuilds the medial axis from the floors.
    void rebuild_medial(
        const Scene& scene,
        std::span<const EnvironmentFloorSample> floors,
        const BakeSettings& settings
    );
    // Builds the bake scene with `threads` and rebuilds from it.
    void rebuild_medial(
        const BakeScene& scene,
        std::span<const EnvironmentFloorSample> floors,
        const BakeSettings& settings,
        unsigned threads = 1
    );
    std::vector<std::vector<unsigned>> rooms;  // Floors of each room.
    // Returns the floor of `room` that is clear of walls and nearest its middle.
    [[nodiscard]] unsigned centre(
        std::span<const EnvironmentFloorSample> floors, unsigned room
    ) const;
    // Tangent of the nearest medial segment; open room centres have no preferred direction.
    [[nodiscard]] ProbeFrame frame(
        std::span<const EnvironmentFloorSample> floors,
        unsigned room,
        Float3 position,
        float radius = 24
    ) const;
};

// Absorb small adjoining basins while retaining medium boundaries and real bottlenecks.
void merge_small_watershed_regions(
    std::span<const EnvironmentFloorSample> floors,
    RoomLayout& layout,
    const Scene* scene = nullptr,
    const BakeSettings& settings = {}
);

// Add directed airborne edges between walking components without merging their lighting spaces.
void connect_room_links(
    RoomLayout& layout,
    const RoomDistanceField& field,
    const Scene& scene,
    const BakeSettings& settings
);

// Groups the floors into rooms and fills their clearance and ceilings. `floors` gains each floor's
// island.
RoomLayout prepare_room_layout(
    const BakeScene& scene,
    std::vector<EnvironmentFloorSample>& floors,
    const BakeSettings& settings,
    unsigned threads = 0,
    const BakeScene* gameplay_collision = nullptr
);

// Returns `source` turned and sized to fit the floors near it; `refine_corridors` lets corridors
// shrink their cross-section.
ProbeGrid fit_room_grid(
    const ProbeGrid& source,
    const BakeScene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    bool refine_corridors = false
);

// A probe grid and the islands it covers.
struct CoverageProbeGrid {
    std::vector<unsigned> islands;  // Islands it covers.
    ProbeGrid grid;                 // The grid.
};

// Search recentered yaw/pitch allocations against padded probe costs; refit budget-sized splits.
std::vector<CoverageProbeGrid> coverage_probe_grids(
    const ProbeGrid& prototype,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    Float3 spacing,
    unsigned maximum_probes = 4096,
    unsigned maximum_grids = 1024
);

// Floor edges already establish collision walkability. Render geometry supplies wall clearance;
// floor height and authored transitions remain hard cuts, while local GI/sky noise does not.
RoomLayout room_layout(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    bool build_medial = true,
    bool reflection_watershed = false,
    const Scene* receiver_collision = nullptr
);
}  // namespace openrac::lighting::bake_detail
