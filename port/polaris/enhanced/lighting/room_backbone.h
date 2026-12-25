// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The backbone of a room layout: one hub per open area joined by its entrance routes, and the
// repair of gaps in its floor.

#pragma once
#include "polaris/enhanced/lighting/room_distance_field.h"

namespace openrac::lighting::bake_detail {
// The skeleton of the rooms' medial field: its edges, hubs and entrances.
struct RoomBackbone {
    std::vector<std::vector<unsigned>> skeleton;  // Linked nodes of each node.
    std::vector<unsigned> centres;                // Hub nodes, one per open area.
    std::vector<unsigned> entrances;              // Nodes on checked entrance routes.
};

// One hub per open area; checked entrance routes and narrow passage/dead-end centres.
RoomBackbone room_backbone(
    RoomDistanceField& field, const Scene& scene, const BakeSettings& settings
);
// Recover continuously supported floor paths missing from the coarse source lattice.
void repair_backbone_floor_gaps(
    RoomDistanceField& field, const Scene& scene, const BakeSettings& settings
);
}  // namespace openrac::lighting::bake_detail
