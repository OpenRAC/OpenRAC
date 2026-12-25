// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Writes the medial graph debug report of a bake, for the viewer's overlay.

#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "polaris/enhanced/lighting/bake.h"
#include "polaris/enhanced/lighting/room_layout.h"
#include "polaris/enhanced/tools/baker/output/debug_preview.h"
#include "polaris/enhanced/tools/baker/output/environment_stage.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/output/report_storage.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"

namespace openrac::lighting {
namespace {
// Returns the collision floor cells of the saved `inference` report.
std::set<Float3> saved_collision_floors(const json::Value& inference) {
    std::set<Float3> collision_floors;

    // Collect the collision floors.
    for (const auto& cell : inference["cells"].items()) {
        collision_floors.insert(
            {float(cell[0].number()), float(cell[1].number()), float(cell[2].number())}
        );
    }

    return collision_floors;
}

// Returns the island of saved floor `i` of `partition`; throws when the island or the position
// does not match `floor`.
unsigned saved_island(
    const json::Value& partition, unsigned i, const EnvironmentFloorSample& floor
) {
    const auto& saved = partition["samples"][i];
    const auto owner = saved[3].number(-1);

    // Its island must exist.
    if (owner < 0 || owner >= double(partition["islands"].items().size())
        || std::floor(owner) != owner) {
        throw std::runtime_error("invalid saved medial debug island");
    }

    // Its position must match.
    for (unsigned a = 0; a < 3; ++a) {
        // Per axis.
        if (std::abs(saved[a].number() - floor.position[a]) > .001) {
            throw std::runtime_error(
                "medial debug positions differ from the saved bake; rebuild the bake"
            );
        }
    }

    return unsigned(owner);
}

// Adds every saved floor of `partition` to `layout`, one room per physical domain, with its
// clearance and the height bounds of `columns`, and makes the collision floors its medial roots.
// Returns each floor's island.
std::vector<unsigned> add_saved_floors(
    bake_detail::RoomLayout& layout,
    const json::Value& partition,
    const json::Value& columns,
    std::span<const EnvironmentFloorSample> floors,
    const std::set<Float3>& collision_floors
) {
    auto& roots = layout.medial_roots.emplace();
    std::vector<unsigned> islands;
    // Extract one skeleton over continuous physical space. Watershed ownership must not
    // create a new root and branches at every lighting island along a single tunnel.
    std::map<std::pair<bool, bool>, unsigned> domains;

    // Check each saved floor.
    for (unsigned i = 0; i < floors.size(); ++i) {
        const auto& saved = partition["samples"][i];

        islands.push_back(saved_island(partition, i, floors[i]));

        // Collision floors are roots.
        if (collision_floors.contains(floors[i].position)) {
            roots.push_back(i);
        }

        // Water heights vary slightly across triangle interpolation and gently sloping pools.
        // They are positions, not domain identities. Geometry and field-layer checks separate
        // disconnected/stacked water while allowing one surface to share a centreline.
        // Generated basin-bed samples and real submerged collision floors describe the
        // same underwater domain. Their sampling provenance must not produce parallel axes.
        const auto key =
            std::pair{floors[i].swimming_surface && !floors[i].underwater, floors[i].underwater};
        const auto [domain, added] = domains.try_emplace(key, unsigned(layout.rooms.size()));

        // A new domain is a new room.
        if (added) {
            layout.rooms.emplace_back();
        }

        layout.owners.push_back(domain->second);
        layout.rooms[domain->second].push_back(i);
        layout.clearance.push_back(float(saved[4].number()));
        const auto& column = columns["columns"][i];

        layout.height_bounds.push_back(
            column.items().size() == 5
                ? Float2{float(column[3].number()), float(column[4].number())}
                : floors[i].height_bounds.value_or(
                      Float2{floors[i].position[2] - .8f, floors[i].position[2] + 3.8f}
                  )
        );
    }

    return islands;
}

// Returns the support triangles of the level's gameplay collision; throws when it does not load.
BakeScene support_geometry(const std::filesystem::path& level) {
    // The displayed floor axis must use the displayed gameplay collision. Transport meshes
    // can omit playable decks or have decorative gaps that do not exist in collision.
    const auto collision = load_coverage_collision(level);

    // The collision must load.
    if (!collision) {
        throw std::runtime_error(collision.error().message);
    }

    BakeScene geometry;

    // Copy the support triangles.
    for (const auto& triangle : *collision) {
        // Only support triangles.
        if (triangle.support) {
            BakeTriangle solid;

            solid.vertices = triangle.vertices;
            geometry.triangles.push_back(solid);
        }
    }

    return geometry;
}

// Returns the floor of `room` nearest to `point`, or 0 when none is nearer than infinity.
unsigned nearest_floor(
    Float3 point, std::span<const unsigned> room, std::span<const EnvironmentFloorSample> floors
) {
    float closest = std::numeric_limits<float>::infinity();
    unsigned selected = 0;

    // Find the nearest floor in the point's room.
    for (auto source_index : room) {
        float squared = 0;

        // Squared distance.
        for (unsigned a = 0; a < 3; ++a) {
            const float d = point[a] - floors[source_index].position[a];

            squared += d * d;
        }

        // Keep the nearest.
        if (squared < closest) {
            closest = squared;
            selected = source_index;
        }
    }

    return selected;
}
}  // namespace

void write_debug_medial(const std::filesystem::path& level, const std::filesystem::path& bake) {
    // Both saved files are needed.
    if (!std::filesystem::exists(bake / "placement-islands.json")
        || !report_exists(bake / "interior-inference.json")) {
        return;
    }

    const auto partition = bake_json::document(bake / "placement-islands.json");

    // Watershed bakes already wrote their routes.
    if (partition["method"].string() == "layered_watershed") {
        return;  // Production routes were written from this same graph.
    }

    const auto columns = std::filesystem::exists(bake / "medial-axis.json")
                             ? bake_json::document(bake / "medial-axis.json")
                             : json::Value{};
    const auto profile = load_level_bake_profile(level);
    const auto floors = read_environment_floors(bake, level, profile.activation.bake.traversal);

    // The floor graph must match the saved bake.
    if (floors.size() != partition["samples"].items().size()) {
        throw std::runtime_error(
            "medial debug floor graph differs from the saved bake; rebuild the bake"
        );
    }

    bake_detail::RoomLayout layout;

    layout.medial_water_footprint = true;
    // Only the collision-floor graph was reached from gameplay evidence. Water receivers
    // are all marked as placement anchors, including disconnected parts of an authored pool.
    const auto collision_floors =
        saved_collision_floors(read_report_object(bake / "interior-inference.json"));
    const auto islands = add_saved_floors(layout, partition, columns, floors, collision_floors);
    const auto geometry = support_geometry(level);
    auto settings = profile.activation.bake;

    // This overlay is the supported centreline, not a graph of possible gameplay shortcuts.
    // Its field already crosses lighting boundaries; pairwise landing links add redundant webs.
    settings.traversal.jump_distance = 0;
    layout.rebuild_medial(geometry, floors, settings);

    // Keep the viewer's island filter without letting that label shape the centreline.
    for (unsigned i = 0; i < layout.medial_points.size(); ++i) {
        const auto selected =
            nearest_floor(layout.medial_points[i], layout.rooms[layout.medial_owners[i]], floors);

        layout.medial_owners[i] = islands[selected];
        layout.medial_display_offsets.push_back(
            floors[selected].swimming_surface && !floors[selected].underwater ? .15f : 1.25f
        );
    }

    write_medial_axis_report(bake, layout, floors);
}
}  // namespace openrac::lighting
