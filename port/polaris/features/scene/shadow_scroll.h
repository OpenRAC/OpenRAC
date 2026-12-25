// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A scrolling shadow map: a square depth image used as a torus, so that when its light-space
// window moves by whole texels only the newly exposed strips are redrawn. The grid keeps the
// projection's extent and depth range fixed between refreshes so that kept texels stay valid.

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "polaris/core/renderer.h"

namespace openrac::scene {

// A logical update rectangle and its contiguous destination in the toroidal image.
struct ShadowScrollRegion {
    std::array<int, 4> logical{};   // x, y, width, height in the window, from its corner.
    std::array<int, 4> physical{};  // x, y, width, height in the image.
};

// One frame's result from ShadowScrollGrid::update: the projection and what to redraw.
struct ShadowScrollUpdate {
    renderer::Mat4 matrix = renderer::identity();  // Light projection of the whole window.
    std::array<std::int64_t, 2> origin{};          // The window's corner in world texel cells.
    std::array<int, 2> offset{};                   // The origin wrapped into the image.
    std::vector<ShadowScrollRegion> regions;       // The rectangles to clear and redraw.
    bool full = false;                             // True when the whole image is redrawn.
};

// Returns `coordinate` wrapped into [0, `resolution`). Throws std::invalid_argument when
// `resolution` is not positive.
// Positive modulo also handles negative world-space texel coordinates.
int shadow_wrap(std::int64_t coordinate, int resolution);

// Returns the regions to redraw when the window's corner moves from `previous` to `next`: the
// whole image when `full` is true or the move is a full side or more. Throws
// std::invalid_argument when `resolution` is not positive.
// Newly exposed strips, split at physical wrap seams, with no duplicate corner updates.
std::vector<ShadowScrollRegion> shadow_scroll_regions(
    std::array<std::int64_t, 2> previous,
    std::array<std::int64_t, 2> next,
    int resolution,
    bool full
);

// Maps a dirty logical region into its physical image coordinates without wrapping vertices.
renderer::Mat4 shadow_scroll_matrix(
    const ShadowScrollUpdate& update, const ShadowScrollRegion& region, int resolution
);

// Narrows caster culling to a scissored rectangle while retaining the full light-depth interval.
renderer::Mat4 shadow_region_clip(
    const renderer::Mat4& matrix, const std::array<int, 4>& rect, int resolution
);

// The state of one scrolling shadow map: its light basis, extent, depth range and the window's
// corner last frame. Used on the render thread only.
class ShadowScrollGrid {
public:
    // Returns the projection and regions for this frame's `requested` light projection, snapped
    // to whole texels. `low` and `high` bound the scene, `generation` changes with the scene and
    // `force` asks for a full redraw. Throws std::invalid_argument on a degenerate projection.
    // Extent and depth stay fixed until coverage, direction or scene changes require a refresh.
    ShadowScrollUpdate update(
        const renderer::Mat4& requested,
        renderer::Vec3 direction,
        renderer::Vec3 low,
        renderer::Vec3 high,
        int resolution,
        std::uint64_t generation,
        bool force
    );

    // Makes the next update a full refresh.
    void invalidate() { m_valid = false; }

private:
    // Sets `result`'s window corner and wrap offset: this frame's `requested` centre snapped to a
    // whole texel cell, or last frame's cell when it moved less than the extent's spare margin
    // allows and no `reset` happened. Throws std::invalid_argument on a centre that is not finite
    // or is 1e12 texels out.
    void snap_window(
        const renderer::Mat4& requested,
        float requested_radius,
        int resolution,
        bool reset,
        ShadowScrollUpdate& result
    ) const;

    // Returns the orthographic projection of the kept extent and depth range for the window with
    // its corner at `origin`, in light space.
    [[nodiscard]] renderer::Mat4 window_projection(
        const std::array<std::int64_t, 2>& origin, int resolution
    ) const;

    bool m_valid = false;                           // False before the first update.
    renderer::Vec3 m_direction{};                   // Light direction the basis was built for.
    renderer::Mat4 m_basis = renderer::identity();  // World to light space.
    float m_radius = 0, m_zlow = 0, m_zhigh = 0;    // Half-width and light-depth range kept.
    std::uint64_t m_generation = 0;                 // Scene generation the extent was set for.
    std::array<std::int64_t, 2> m_origin{};         // The window's corner last update.
    int m_resolution = 0;                           // Image side in texels.
};
}  // namespace openrac::scene
