// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow atlas's layout: one depth target holding the four sun cascades and the hero's map,
// each in a rectangle of its own (shadow_atlas_renderer.cpp, make_shadow_atlas).

#pragma once
#include <array>
#include <cstddef>

#include "renderer/settings/shadow_settings.h"

namespace openrac::scene {
// The atlas's side in texels at full shadow quality.
inline constexpr int kShadowAtlasSize = 3072;
// Space uses the last two sun rectangles for the world fill and the ship's fill map.
inline constexpr unsigned kSpaceSunCascades = 2;
inline constexpr unsigned kSpaceFillCascade = 2;
inline constexpr unsigned kSpaceShipFill = 3;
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

// Returns the groups of views to redraw this frame, as bit masks of view indices (bit 4 is the
// hero); unused groups are 0. `kept` has a bit set for each far cascade kept from an earlier
// frame. The first group is always the nearest cascade, with the hero's view when `hero` is true.
//
// Each group is cleared through its bounding rectangle. Far cascades may share a pass only
// while they are adjacent, so the clear never crosses a retained cascade between them.
constexpr std::array<unsigned, 4> shadow_atlas_redraw_groups(unsigned kept, bool hero) {
    std::array<unsigned, 4> groups{1u | (hero ? 1u << 4 : 0u)};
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
