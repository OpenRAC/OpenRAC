// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The horizontal distance from a point to the nearest wall, and the field of those distances over a
// room's floor.

#pragma once
#include <map>
#include <tuple>

#include "polaris/enhanced/lighting/environment_bake.h"

namespace openrac::lighting::bake_detail {
struct Scene;
struct RoomLayout;

// The distance from a point to the nearest wall.
struct RoomWallDistance {
    float distance = 32;  // Distance in world units; the search radius when none.
    Float3 closest{};     // Closest wall point.
    bool found = false;   // True when a wall was found.
};

// Unsigned Euclidean distance to the geometry's horizontal cross-section. No authored normals,
// floor planes or artificial analysis caps participate in the horizontal field.
// If no section is closer than the search radius, return the radius with found = false.
RoomWallDistance room_wall_distance(
    const Scene& scene,
    Float3 position,
    float radius = RoomWallDistance{}.distance,
    Float3 up = {0, 0, 1}
);

// One node of the room distance field.
struct RoomFieldNode {
    Float3 position{};                 // Supporting floor, not the sampling height.
    RoomWallDistance wall;             // Nearest wall.
    unsigned room = 0;                 // Room it belongs to.
    bool ridge = false;                // True once moved onto the field's centre ridge.
    std::vector<unsigned> neighbours;  // Indices of linked nodes.
};

// The distance field of every room, with the floor columns each room covers.
struct RoomDistanceField {
    bool water_footprint = false;      // True when water rooms use their own footprint.
    float step = 1;                    // Cell size in world units.
    std::vector<RoomFieldNode> nodes;  // Every node.
    // Floor heights per room and cell.
    std::map<std::tuple<unsigned, int, int>, std::vector<float>> domain;
    std::vector<bool> swimming_rooms;   // True for each room the player swims in.
    std::vector<bool> submerged_rooms;  // True for each room under water.
    // Water height of each room, when it has one.
    std::vector<std::optional<float>> water_heights;
    // Returns true when a cell of `room` holds a floor within 0.75 units of `position`.
    [[nodiscard]] bool contains(Float3 position, unsigned room) const;
    // Returns true when the segment `a` to `b` stays inside `room`'s cells.
    [[nodiscard]] bool connects(Float3 a, Float3 b, unsigned room) const;
    // Debug water paths require both waterline and swimmer clearance; floors require body clearance.
    [[nodiscard]] bool path_clear(
        const Scene& scene, Float3 a, Float3 b, unsigned room, const BakeSettings& settings
    ) const;
};

// Builds the field over the floors of each room in `layout`.
RoomDistanceField room_distance_field(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const RoomLayout& layout,
    const BakeSettings& settings
);
// Returns the floor under `position`, when there is one.
std::optional<Float3> room_floor_position(
    const Scene& scene, Float3 position, const BakeSettings& settings
);
// Recheck real floor support and body/head visibility before smoothing or adding a shortcut.
bool room_path_clear(const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings);
// Supported walking with slope-aware radius contact, lateral walls and full headroom.
bool room_supported_path_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
);
// Body/head clearance without requiring support between endpoints, for swimming and jump approaches.
bool room_body_path_clear(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings, bool swimming = false
);
// Follow supported floor through a bounded height dip instead of requiring a flat endpoint chord.
// Empty means the route has a missing floor, excessive step, wall or insufficient player clearance.
std::vector<Float3> room_floor_path(
    const Scene& scene, Float3 a, Float3 b, const BakeSettings& settings
);
}  // namespace openrac::lighting::bake_detail
