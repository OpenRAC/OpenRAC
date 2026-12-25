// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The geometry of shadow volumes: the game's capsule proxies swept along the light into closed
// prisms for stencil counting (shadow_volume.cpp).

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::renderer {

// A posed retail shadow proxy, in world units. Nonpositive segment counts
// describe flat capsule ends; negative counts extend the end by -count/256.
struct ShadowCapsule {
    Vec3 a{}, b{};                       // The centres of its two ends.
    float radius_a = 0, radius_b = 0;    // The radius of each end.
    int segments_a = 0, segments_b = 0;  // The ring size of each end (see above).
};

// One more caster with its own direction and slab: any moby the game queues a shadow for (and the
// hero where GameProfile::hero_shadow_in_sets); `moby` identifies it from one tick to the next.
struct ShadowSet {
    std::uint32_t moby = 0;                       // The caster's identity across ticks.
    std::vector<ShadowCapsule> capsules;          // Its proxies.
    Vec3 extrusion{};                             // The direction and length to sweep them along.
    std::optional<std::array<float, 2>> heights;  // Its lower and upper receiver planes' z.
};

// Returns the triangles of closed, consistently wound prisms of the proxies' silhouettes
// perpendicular to extrusion. Caps make depth-fail stencil counting work inside a volume too.
std::vector<Vec3> shadow_volumes(
    std::span<const ShadowCapsule> capsules,
    Vec3 extrusion,
    std::optional<std::array<float, 2>> heights = std::nullopt
);

}  // namespace openrac::renderer
