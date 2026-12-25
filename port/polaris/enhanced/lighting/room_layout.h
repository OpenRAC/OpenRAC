// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounded playable space and an unsigned-distance-field medial graph.

#pragma once
#include "polaris/enhanced/lighting/environment_bake.h"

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
};

// Add directed airborne edges between walking components without merging their lighting spaces.
void connect_room_links(
    RoomLayout& layout,
    const RoomDistanceField& field,
    const Scene& scene,
    const BakeSettings& settings
);
}  // namespace openrac::lighting::bake_detail
