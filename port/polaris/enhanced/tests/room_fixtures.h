// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Room layouts for the medial path tests: every set of linked floors is one room.

#pragma once
#include <limits>

#include "polaris/enhanced/lighting/bake_scene.h"
#include "polaris/enhanced/lighting/room_layout.h"

namespace openrac::lighting::bake_test {
// Returns the rooms of `floors` with their medial paths and links through `scene`.
inline bake_detail::RoomLayout linked_rooms(
    const bake_detail::Scene& scene,
    const std::vector<EnvironmentFloorSample>& floors,
    const BakeSettings& settings = {}
) {
    constexpr unsigned kNoRoom = ~0u;
    bake_detail::RoomLayout layout;

    layout.owners.assign(floors.size(), kNoRoom);

    // Flood a room from each floor that has none.
    for (unsigned first = 0; first < floors.size(); ++first) {
        // Heights without bounds are open above.
        layout.height_bounds.push_back(
            floors[first].height_bounds.value_or(
                Float2{floors[first].position[2], std::numeric_limits<float>::infinity()}
            )
        );

        if (layout.owners[first] != kNoRoom) {
            continue;
        }

        const auto room = static_cast<unsigned>(layout.rooms.size());
        auto& members = layout.rooms.emplace_back(1, first);

        layout.owners[first] = room;

        // The list grows while it is walked.
        for (std::size_t i = 0; i < members.size(); ++i) {
            for (auto next : floors[members[i]].neighbours) {
                if (layout.owners[next] == kNoRoom) {
                    layout.owners[next] = room;
                    members.push_back(next);
                }
            }
        }
    }

    layout.rebuild_medial(scene, floors, settings);

    return layout;
}
}  // namespace openrac::lighting::bake_test
