// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The scrolling shadow map of shadow_scroll.h: the wrap, the exposed strips, the per-region
// matrices and the grid that keeps the projection fixed between refreshes.

#include "polaris/features/scene/shadow_scroll.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace openrac::scene {
namespace {
// Split one logical rectangle wherever its physical image coordinates wrap.
void split_region(
    std::vector<ShadowScrollRegion>& regions,
    std::array<int, 4> rect,
    std::array<std::int64_t, 2> origin,
    int size
) {
    // Walk the rows of pieces, each ending at the image's bottom edge or the rectangle's.
    for (int y = rect[1]; y < rect[1] + rect[3];) {
        const int py = shadow_wrap(origin[1] + y, size);
        const int height = std::min(rect[1] + rect[3] - y, size - py);

        // Walk the pieces of the row, each ending at the image's right edge or the rectangle's.
        for (int x = rect[0]; x < rect[0] + rect[2];) {
            const int px = shadow_wrap(origin[0] + x, size);
            const int width = std::min(rect[0] + rect[2] - x, size - px);

            regions.push_back({{x, y, width, height}, {px, py, width, height}});
            x += width;
        }

        y += height;
    }
}

// Project all scene bounds onto the light's depth axis, independent of the camera.
std::array<float, 2> depth_bounds(
    const renderer::Mat4& basis, renderer::Vec3 low, renderer::Vec3 high
) {
    // An empty box (low past high) gives a fixed default depth range.
    if (low[0] > high[0]) {
        return {-1024, 1024};
    }

    float near = 3e38f;
    float far = -3e38f;

    // Take the depth of each of the box's eight corners.
    for (unsigned c = 0; c < 8; ++c) {
        renderer::Vec3 point;

        // Bit k of the corner number picks the high or low side on axis k.
        for (unsigned k = 0; k < 3; ++k) {
            point[k] = c & (1u << k) ? high[k] : low[k];
        }

        const float z = renderer::transform_point(basis, point)[2];

        near = std::min(near, z);
        far = std::max(far, z);
    }

    return {near, far};
}

// Returns the half-width the `requested` projection covers (1 over its x scale). Throws
// std::invalid_argument when it has no x scale, `resolution` is not positive or `direction` is
// zero or not finite.
float checked_radius(const renderer::Mat4& requested, renderer::Vec3 direction, int resolution) {
    const float length = std::sqrt(
        requested[0] * requested[0] + requested[4] * requested[4] + requested[8] * requested[8]
    );

    // A projection with no x scale, a bad side or a zero or non-finite light direction is unusable.
    if (!(length > 0) || !std::isfinite(length) || resolution <= 0 || !std::isfinite(direction[0])
        || !std::isfinite(direction[1]) || !std::isfinite(direction[2])
        || (direction[0] == 0 && direction[1] == 0 && direction[2] == 0)) {
        throw std::invalid_argument("invalid scrolling shadow projection");
    }

    return 1 / length;
}

// Returns the light-depth range of the scene box (`low` to `high`) in `basis`, widened to hold
// the depth range of the `requested` projection. Throws std::invalid_argument when that
// projection's depth scale or offset is not usable.
std::array<float, 2> requested_depth_bounds(
    const renderer::Mat4& requested,
    const renderer::Mat4& basis,
    renderer::Vec3 low,
    renderer::Vec3 high
) {
    auto bounds = depth_bounds(basis, low, high);

    const float zscale = std::sqrt(
        requested[2] * requested[2] + requested[6] * requested[6] + requested[10] * requested[10]
    );

    // The requested depth scale and offset must be usable to place its depth range.
    if (!(zscale > 0) || !std::isfinite(zscale) || !std::isfinite(requested[14])) {
        throw std::invalid_argument("invalid scrolling shadow depth");
    }

    const float zcentre = -requested[14] / zscale;

    bounds[0] = std::min(bounds[0], zcentre - 1 / zscale);
    bounds[1] = std::max(bounds[1], zcentre + 1 / zscale);

    return bounds;
}
}  // namespace

int shadow_wrap(std::int64_t coordinate, int resolution) {
    // A zero or negative side has no wrap.
    if (resolution <= 0) {
        throw std::invalid_argument("invalid shadow scroll resolution");
    }

    const auto remainder = coordinate % resolution;

    return static_cast<int>(remainder < 0 ? remainder + resolution : remainder);
}

std::vector<ShadowScrollRegion> shadow_scroll_regions(
    std::array<std::int64_t, 2> previous, std::array<std::int64_t, 2> next, int size, bool full
) {
    // A zero or negative side has no wrap.
    if (size <= 0) {
        throw std::invalid_argument("invalid shadow scroll resolution");
    }

    const auto dx = next[0] - previous[0];
    const auto dy = next[1] - previous[1];
    std::vector<ShadowScrollRegion> regions;

    // A full refresh, or a move of a whole side or more, redraws the whole image.
    if (full || std::abs(dx) >= size || std::abs(dy) >= size) {
        split_region(regions, {0, 0, size, size}, next, size);
        return regions;
    }

    const int width = static_cast<int>(std::abs(dx));
    const int height = static_cast<int>(std::abs(dy));

    // A sideways move exposes a full-height strip on the side the window moved towards.
    if (width) {
        split_region(regions, {dx > 0 ? size - width : 0, 0, width, size}, next, size);
    }

    // A vertical move exposes a strip along the top or bottom, less the corner already redrawn.
    if (height && width < size) {
        split_region(
            regions,
            {dx < 0 ? width : 0, dy > 0 ? size - height : 0, size - width, height},
            next,
            size
        );
    }

    return regions;
}

renderer::Mat4 shadow_scroll_matrix(
    const ShadowScrollUpdate& update, const ShadowScrollRegion& region, int resolution
) {
    auto matrix = update.matrix;

    // Each region belongs to one world-aligned image-sized tile. Integer tile translations avoid
    // cancellation between a changing camera translation and its physical wrap offset.
    for (unsigned k = 0; k < 2; ++k) {
        const auto tile = (update.origin[k] + region.logical[k] - region.physical[k]) / resolution;

        matrix[12 + k] = static_cast<float>(-1 - 2 * tile);
    }

    return matrix;
}

renderer::Mat4 shadow_region_clip(
    const renderer::Mat4& matrix, const std::array<int, 4>& rect, int resolution
) {
    auto clipped = matrix;

    // Scale and shift x and y so the rectangle fills the clip square; depth is left alone.
    for (unsigned k = 0; k < 2; ++k) {
        const float scale = static_cast<float>(resolution) / static_cast<float>(rect[2 + k]);

        const float centre = (2.f * static_cast<float>(rect[k]) + static_cast<float>(rect[2 + k]))
                                 / static_cast<float>(resolution)
                             - 1;

        // Each column of the matrix gets the same shift and scale on row k.
        for (unsigned c = 0; c < 4; ++c) {
            clipped[c * 4 + k] = (matrix[c * 4 + k] - centre * matrix[c * 4 + 3]) * scale;
        }
    }

    return clipped;
}

// NOLINTNEXTLINE(readability-function-size): public API with seven inputs, kept for its callers
ShadowScrollUpdate ShadowScrollGrid::update(
    const renderer::Mat4& requested,
    renderer::Vec3 direction,
    renderer::Vec3 low,
    renderer::Vec3 high,
    int resolution,
    std::uint64_t generation,
    bool force
) {
    const float requested_radius = checked_radius(requested, direction, resolution);

    const auto basis = renderer::look_along(
        {0, 0, 0},
        direction,
        std::abs(renderer::normalize(direction)[2]) > .95f ? renderer::Vec3{0, 1, 0}
                                                           : renderer::Vec3{0, 0, 1}
    );
    const auto bounds = requested_depth_bounds(requested, basis, low, high);

    const bool reset = !m_valid || direction != m_direction || generation != m_generation
                       || resolution != m_resolution || requested_radius > m_radius
                       || bounds[0] < m_zlow || bounds[1] > m_zhigh;

    // A refresh sets a new extent 5% wider than asked and a depth range with 128 units of margin,
    // so small changes after it fit without another refresh.
    if (reset) {
        m_radius = std::ceil(requested_radius * 1.05f);
        m_zlow = bounds[0] - 128;
        m_zhigh = bounds[1] + 128;
        m_basis = basis;
        m_direction = direction;
        m_generation = generation;
        m_resolution = resolution;
    }

    ShadowScrollUpdate result;

    result.full = reset || force;
    snap_window(requested, requested_radius, resolution, reset, result);
    result.full = result.full || std::abs(result.origin[0] - m_origin[0]) >= resolution
                  || std::abs(result.origin[1] - m_origin[1]) >= resolution;
    result.matrix = renderer::multiply(window_projection(result.origin, resolution), m_basis);
    result.regions = shadow_scroll_regions(m_origin, result.origin, resolution, result.full);
    m_origin = result.origin;
    m_valid = true;

    return result;
}

void ShadowScrollGrid::snap_window(
    const renderer::Mat4& requested,
    float requested_radius,
    int resolution,
    bool reset,
    ShadowScrollUpdate& result
) const {
    const double texel = 2.0 * m_radius / resolution;

    // Snap the window's centre to a whole texel cell on x and y.
    for (unsigned k = 0; k < 2; ++k) {
        const double centre = -requested[12 + k] * requested_radius;

        // A non-finite centre, or one 1e12 texels out, is unusable.
        if (!std::isfinite(centre) || std::abs(centre / texel) > 1e12) {
            throw std::invalid_argument("invalid scrolling shadow origin");
        }

        const double requested_cell = centre / texel;
        const auto previous_cell = m_origin[k] + resolution / 2;
        // Retain a cell through tiny camera/snap fluctuations. The frozen projection's existing
        // coverage margin bounds this deadband, so it cannot expose uncovered receivers.
        const double hold = std::min(1.0, (m_radius - requested_radius) / texel);

        const auto cell =
            !reset && std::abs(requested_cell - static_cast<double>(previous_cell)) <= hold
                ? previous_cell
                : static_cast<std::int64_t>(std::llround(requested_cell));
        result.origin[k] = cell - resolution / 2;
        result.offset[k] = shadow_wrap(result.origin[k], resolution);
    }
}

renderer::Mat4 ShadowScrollGrid::window_projection(
    const std::array<std::int64_t, 2>& origin, int resolution
) const {
    renderer::Mat4 projection = renderer::identity();

    projection[0] = projection[5] = 1 / m_radius;
    projection[12] = static_cast<float>(-2.0 * static_cast<double>(origin[0]) / resolution - 1);
    projection[13] = static_cast<float>(-2.0 * static_cast<double>(origin[1]) / resolution - 1);
    projection[10] = 2 / (m_zhigh - m_zlow);
    projection[14] = -(m_zhigh + m_zlow) / (m_zhigh - m_zlow);

    return projection;
}
}  // namespace openrac::scene
