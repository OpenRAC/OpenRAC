// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow atlas's layout: one depth target holding the four sun cascades and the hero's map,
// each in a rectangle of its own (shadow_atlas_renderer.cpp, make_shadow_atlas).

#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "polaris/core/settings/shadow_settings.h"

namespace openrac::scene {
// The atlas's side in texels at full shadow quality.
inline constexpr int kShadowAtlasSize = 3072;
// The ship's local fill map can use the last directional slot if it is free.
inline constexpr unsigned kShipFillShadowSlot = renderer::kDirectionalCascadeSlots - 1;
// x, y, width, height; four sun cascades followed by the hero view. The nearest cascade and the
// hero's map, drawn every frame, share the top; cascades 1 to 3 sit in a row below, so that a frame
// that keeps some of them (shadow-far-alternate) draws the others in a pass that covers only their
// own rectangles and neither loads nor stores the kept ones.
inline constexpr std::array<std::array<int, 4>, 5> kShadowAtlasRects{
    {{0, 0, 2048, 2048},
     {0, 2048, 1024, 1024},
     {1024, 2048, 1024, 1024},
     {2048, 2048, 1024, 1024},
     {2048, 0, 512, 512}}
};

// The atlas's side and its five rectangles at one shadow quality.
struct ShadowAtlasLayout {
    int size = kShadowAtlasSize;                                  // Side in texels.
    std::array<std::array<int, 4>, 5> rects = kShadowAtlasRects;  // As kShadowAtlasRects, scaled.
};

// Returns the atlas layout for `quality`: the side and the rectangles divided by the quality's
// divisor, with the hero's rectangle given the hero map's own resolution.
constexpr ShadowAtlasLayout shadow_atlas_layout(renderer::ShadowQuality quality) {
    ShadowAtlasLayout layout;
    const int divisor = renderer::shadow_resolution_divisor(quality);

    layout.size /= divisor;

    // Every rectangle shrinks with the atlas.
    for (auto& rect : layout.rects) {
        // x, y, width and height all scale by the same divisor.
        for (auto& coordinate : rect) {
            coordinate /= divisor;
        }
    }

    layout.rects[4][2] = layout.rects[4][3] = renderer::hero_shadow_resolution(quality);

    return layout;
}

// Terrain joins the far static depth only when its LOD and authored deformation are unchanged.
struct FarTerrainCache {
    bool included = false;

    // Returns true when caster membership changes and the cached maps must be invalidated.
    bool update(
        bool available, const std::array<float, 4>& depth, float scale, std::uint64_t lod_revision
    ) {
        constexpr unsigned stable_required = 6;

        if (available && depth == m_depth && scale == m_scale && lod_revision == m_lod_revision) {
            m_stable_frames = std::min(m_stable_frames + 1, stable_required);
        } else {
            m_stable_frames = 0;
            m_depth = depth;
            m_scale = scale;
            m_lod_revision = lod_revision;
        }

        const bool next = m_stable_frames == stable_required;
        const bool changed = next != included;

        included = next;

        return changed;
    }

private:
    std::array<float, 4> m_depth{};
    float m_scale = 0;
    std::uint64_t m_lod_revision = 0;
    unsigned m_stable_frames = 0;
};

// Returns the groups of views to redraw this frame, as bit masks of view indices (bit 4 is the
// hero); unused groups are 0. `kept` has a bit set for each cascade kept from an earlier
// frame. The first group is the near cascade when redrawn, and the hero's view when requested.
//
// Each group is cleared through its bounding rectangle. Far cascades may share a pass only
// while they are adjacent, so the clear never crosses a retained cascade between them.
constexpr std::array<unsigned, 4> shadow_atlas_redraw_groups(unsigned kept, bool hero) {
    std::array<unsigned, 4> groups{(1u & ~kept) | (hero ? 1u << 4 : 0u)};
    std::size_t next = 1;
    unsigned run = 0;

    // Walk the far cascades, gathering runs of adjacent redrawn ones.
    for (unsigned i = 1; i < 4; ++i) {
        // A redrawn cascade extends the run; a kept one closes the run before it.
        if (!(kept & (1u << i))) {
            run |= 1u << i;
        } else if (run) {
            groups[next++] = run;
            run = 0;
        }
    }

    // The last run may reach cascade 3 with no kept cascade after it to close it.
    if (run) {
        groups[next] = run;
    }

    return groups;
}
}  // namespace openrac::scene
