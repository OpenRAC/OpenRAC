// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's hidden effects (photo_hide.h).

#include "game/common/frontend/photo_hide.h"

#include <algorithm>

namespace openrac::frontend {
namespace {

// How far past a hidden moby's sphere its own glow or spark may reach, as a share of the radius.
constexpr float kReach = 1.5f;

// Whether the point `x`, `y`, `z` is inside `sphere` grown by kReach.
bool inside(const std::array<float, 4>& sphere, float x, float y, float z) {
    const float dx = x - sphere[0];
    const float dy = y - sphere[1];
    const float dz = z - sphere[2];
    const float reach = sphere[3] * kReach;

    return dx * dx + dy * dy + dz * dz <= reach * reach;
}

}  // namespace

bool HiddenMobys::has(std::uint32_t address) const {
    return address != 0 && std::binary_search(addresses.begin(), addresses.end(), address);
}

bool HiddenMobys::knows(std::uint32_t address) const {
    return address != 0 && std::binary_search(live.begin(), live.end(), address);
}

bool hides_quad(const HiddenMobys& hidden, const renderer::EffectQuad& quad) {
    // Sky sprites belong to no moby.
    if (quad.sky) {
        return false;
    }

    // Any maker the game names that is hidden.
    if (hidden.has(quad.parent) || hidden.has(quad.attachment) || hidden.has(quad.owners[0])
        || hidden.has(quad.owners[1])) {
        return true;
    }

    // The maker is known and shown: the effect stays, also in front of a hidden moby.
    if (quad.parent != 0 || quad.attachment != 0 || hidden.knows(quad.owners[0])) {
        return false;
    }

    // No maker: it goes when all of it is on a hidden moby.
    return std::any_of(hidden.spheres.begin(), hidden.spheres.end(), [&](const auto& sphere) {
        return std::all_of(std::begin(quad.corner), std::end(quad.corner), [&](const auto& c) {
            return inside(sphere, c[0], c[1], c[2]);
        });
    });
}

bool hides_strip(
    const HiddenMobys& hidden,
    const renderer::EffectStrip& strip,
    std::span<const renderer::EffectVertex> vertices
) {
    // Its parent says whose it is.
    if (strip.previous_parent != 0) {
        return hidden.has(strip.previous_parent);
    }

    // An empty strip is on nothing.
    if (vertices.empty()) {
        return false;
    }

    // No parent: it goes when all of it is on a hidden moby, which a sea or a river never is.
    return std::any_of(hidden.spheres.begin(), hidden.spheres.end(), [&](const auto& sphere) {
        return std::all_of(vertices.begin(), vertices.end(), [&](const auto& v) {
            return inside(sphere, v.x, v.y, v.z);
        });
    });
}

void collapse_quad(renderer::EffectQuad& quad) {
    // Every corner on the first one.
    for (auto& corner : quad.corner) {
        std::copy(std::begin(quad.corner[0]), std::end(quad.corner[0]), std::begin(corner));
    }
}

void collapse_strip(std::span<renderer::EffectVertex> vertices) {
    // Every vertex on the first one.
    for (renderer::EffectVertex& vertex : vertices) {
        vertex.x = vertices.front().x;
        vertex.y = vertices.front().y;
        vertex.z = vertices.front().z;
    }
}

}  // namespace openrac::frontend
