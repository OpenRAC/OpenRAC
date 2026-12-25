// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared validation and fields for collision and render structure picks.
#pragma once

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>

#include "common/json.h"
#include "polaris/enhanced/lighting/probes.h"

namespace openrac::lighting::structure_hint_detail {
inline constexpr std::size_t kMaxStructurePicks = 4096;

inline float number(const json::Value& value, float lower, float upper) {
    const auto n = value.number(std::numeric_limits<double>::quiet_NaN());

    // A value out of range is a bad hint file.
    if (!(n >= lower && n <= upper)) {
        throw std::runtime_error("invalid numeric structure hint field");
    }

    return static_cast<float>(n);
}

inline Float3 point(const json::Value& value) {
    // A point has three coordinates.
    if (value.items().size() != 3) {
        throw std::runtime_error("structure point requires XYZ");
    }

    return {
        number(value[0], -1e6f, 1e6f), number(value[1], -1e6f, 1e6f), number(value[2], -1e6f, 1e6f)
    };
}

// Match the debugger's FNV-1a fingerprint of ordered little-endian float vertex bytes.
inline std::uint32_t triangle_fingerprint(const std::array<Float3, 3>& vertices) {
    std::uint32_t hash = 2166136261u;

    // FNV-1a over the vertices' bits, with -0 folded into 0.
    for (const auto& vertex : vertices) {
        // Each coordinate.
        for (const float coordinate : vertex) {
            const auto bits = std::bit_cast<std::uint32_t>(coordinate == 0 ? 0.f : coordinate);

            // Hash the four bytes.
            for (unsigned shift = 0; shift < 32; shift += 8) {
                hash = (hash ^ ((bits >> shift) & 255u)) * 16777619u;
            }
        }
    }

    return hash;
}

// Throws unless hint document `doc` is version 1, holds at most 128 hints and names the level of
// `manifest`.
inline void check_hint_target(const json::Value& doc, const json::Value& manifest) {
    // The hints must be version 1, at most 128, and for this level.
    if (doc["version"].number() != 1 || !doc["hints"].is_array()
        || doc["hints"].items().size() > 128
        || doc["target"]["game"].string() != manifest["game"].string()
        || doc["target"]["version"].string() != manifest["version"].string()
        || doc["target"]["level"].number(-1) != manifest["level"].number(-2)) {
        throw std::runtime_error(
            "structure hints belong to a different level or have an invalid version"
        );
    }
}

// The spacings and distances one hint asks for.
struct HintSpacing {
    float spacing;                // Probe spacing outside; the outside lattice is half of it.
    float interior_cell_spacing;  // Lattice step inside.
    float interior_spacing;       // Probe spacing inside.
    float exterior_spacing;       // Probe spacing of the outside grids.
    float exterior_band;          // How far outside air reaches from the structure.
    float reach;                  // How far a seed may be from the structure.
};

// Reads the spacings of `hint`, with their defaults. Throws on a value out of range.
inline HintSpacing read_spacing(const json::Value& hint) {
    const auto spacing =
        hint.members().contains("spacing") ? number(hint["spacing"], .1f, 128) : 8.f;
    const auto interior_cell_spacing = std::clamp(spacing * .5f, .5f, 4.f) * .5f;

    const auto interior_spacing = hint.members().contains("interior_spacing")
                                      ? number(hint["interior_spacing"], .1f, 128)
                                      : interior_cell_spacing * 1.5f;
    const auto exterior_spacing = hint.members().contains("exterior_spacing")
                                      ? number(hint["exterior_spacing"], .1f, 128)
                                      : spacing;
    const auto exterior_band = number(hint["exterior_band"], .1f, 256);
    const auto reach = std::max(32.f, spacing * 4);

    return {
        spacing, interior_cell_spacing, interior_spacing, exterior_spacing, exterior_band, reach
    };
}

}  // namespace openrac::lighting::structure_hint_detail
