// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sun's shadow cascades of sun_shadow.h: the split, the snapped matrices, the caster volumes.

#include "polaris/features/scene/sun_shadow.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace openrac::scene {
namespace {
using namespace renderer;

// Clears column `c` of the augmented matrix `a` below and above its pivot: picks the row with
// the largest value in the column, swaps it up to row `c`, divides it so its pivot is 1, and
// subtracts it from every other row. Throws std::runtime_error when the column has no usable
// pivot.
void clear_column(double (&a)[4][8], int c) {
    int pivot = c;

    // Pick the row with the largest value in this column, for accuracy.
    for (int r = c + 1; r < 4; ++r) {
        // A larger value makes a better pivot.
        if (std::abs(a[r][c]) > std::abs(a[pivot][c])) {
            pivot = r;
        }
    }

    // A column with no usable pivot means the matrix has no inverse.
    if (!std::isfinite(a[pivot][c]) || std::abs(a[pivot][c]) < 1e-12) {
        throw std::runtime_error("singular shadow camera");
    }

    // Bring the pivot row up to row c.
    for (int k = 0; k < 8; ++k) {
        std::swap(a[c][k], a[pivot][k]);
    }

    const double scale = a[c][c];

    // Divide the pivot row so its pivot becomes 1.
    for (double& value : a[c]) {
        value /= scale;
    }

    // Subtract the pivot row from every other row to clear this column.
    for (int r = 0; r < 4; ++r) {
        // The pivot row itself stays.
        if (r == c) {
            continue;
        }

        const double factor = a[r][c];

        // Every column of the row, the right half too.
        for (int k = 0; k < 8; ++k) {
            a[r][k] -= factor * a[c][k];
        }
    }
}

// Returns the inverse of `m` by Gauss-Jordan elimination in doubles. Throws std::runtime_error
// when `m` is singular.
Mat4 inverse(const Mat4& m) {
    double a[4][8]{};

    // Build the augmented matrix: `m` row by row on the left, the identity on the right.
    for (int r = 0; r < 4; ++r) {
        // `m` is stored column by column.
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m[c * 4 + r];
        }

        a[r][r + 4] = 1;
    }

    // Clear each column in turn below and above its pivot.
    for (int c = 0; c < 4; ++c) {
        clear_column(a, c);
    }

    Mat4 result;

    // The right half now holds the inverse; store it back column by column.
    for (int r = 0; r < 4; ++r) {
        // `result` is stored column by column, like `m`.
        for (int c = 0; c < 4; ++c) {
            result[c * 4 + r] = static_cast<float>(a[r][c + 4]);
        }
    }

    return result;
}

// Returns the point `m` maps (`x`, `y`, `z`) to, after the divide by w. Throws
// std::runtime_error when w is zero or not finite.
Vec3 unproject(const Mat4& m, float x, float y, float z) {
    auto p = transform_point(m, {x, y, z});
    const float w = m[3] * x + m[7] * y + m[11] * z + m[15];

    // A point at infinity, or a broken matrix, has no place in space.
    if (!std::isfinite(w) || std::abs(w) < 1e-12f) {
        throw std::runtime_error("invalid shadow projection");
    }

    // The perspective divide.
    for (auto& v : p) {
        v /= w;
    }

    return p;
}

// A point across the light.
using Point = std::array<float, 2>;

// Writes the convex hull of the sorted `points` to `hull` (Andrew's monotone chain), lower half
// first from the leftmost point, and returns how many points it has.
unsigned convex_hull(const std::array<Point, 8>& points, std::array<Point, 16>& hull) {
    const auto turn = [](Point a, Point b, Point c) {
        return double(b[0] - a[0]) * double(c[1] - a[1])
               - double(b[1] - a[1]) * double(c[0] - a[0]);
    };
    unsigned count = 0;

    // The hull's lower half (Andrew's monotone chain), left to right.
    for (const auto p : points) {
        // Drop points that would make a turn the wrong way.
        while (count >= 2 && turn(hull[count - 2], hull[count - 1], p) <= 0) {
            --count;
        }

        hull[count++] = p;
    }

    const unsigned lower = count;

    // The upper half, right to left, back to the first point.
    for (int i = 6; i >= 0; --i) {
        const auto p = points[static_cast<std::size_t>(i)];

        // Drop points that would make a turn the wrong way, keeping the lower half.
        while (count > lower && turn(hull[count - 2], hull[count - 1], p) <= 0) {
            --count;
        }

        hull[count++] = p;
    }

    // The upper half ends where the lower began.
    if (count) {
        --count;  // repeated first point
    }

    return count;
}

// Returns the caster volume for a cascade's receiver `corners`: the convex hull of the corners
// seen down the light in `basis`, its edges pushed out by `margin`, extruded along the light.
// Empty when the hull is degenerate or has more edges than a volume holds.
SunCascades::CasterVolume caster_volume(
    const std::array<Vec3, 8>& corners, const Mat4& basis, float margin
) {
    std::array<Point, 8> points;

    // Each corner's position across the light.
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const auto p = transform_point(basis, corners[i]);

        // A non-finite corner gives no usable hull.
        if (!std::isfinite(p[0]) || !std::isfinite(p[1])) {
            return {};
        }

        points[i] = {p[0], p[1]};
    }

    std::sort(points.begin(), points.end());
    std::array<Point, 16> hull;
    const unsigned count = convex_hull(points, hull);

    SunCascades::CasterVolume result;

    // A hull of fewer than three points has no area; one of more than six has no room.
    if (count < 3 || count > result.planes.size()) {
        return result;
    }

    // Each hull edge becomes a plane parallel to the light, facing in.
    for (unsigned i = 0; i < count; ++i) {
        const Point a = hull[i];
        const Point b = hull[(i + 1) % count];
        const float x = a[1] - b[1];
        const float y = b[0] - a[0];
        const float length = std::hypot(x, y);

        // A zero-length edge has no normal.
        if (!(length > 1e-6f)) {
            return {};
        }

        auto& plane = result.planes[i];

        // Turn the edge's normal back from light space into world space.
        for (std::size_t k = 0; k < 3; ++k) {
            plane[k] = (x * basis[k * 4] + y * basis[(k * 4) + 1]) / length;
        }

        plane[3] = -(x * a[0] + y * a[1]) / length + margin;
    }

    result.plane_count = count;
    result.margin = margin;

    return result;
}

// Returns the far view distance of the cascade that ends `fraction` of the way out, blending the
// even and the log split between `near` and `distance` by kSunSplitLambda.
float cascade_end(float near, float distance, float fraction) {
    return kSunSplitLambda * near * std::pow(distance / near, fraction)
           + (1 - kSunSplitLambda) * (near + (distance - near) * fraction);
}

// The receiver slice of one cascade: its world corners and their mean.
struct CascadeSlice {
    std::array<Vec3, 8> corners;  // Bits 0 and 1 pick the side of the view, bit 2 the far end.
    Vec3 centre{};                // The mean of the corners.
};

// Returns the slice of the view between view distances `start` and `end`, for the inverse
// projection and view of the camera. Throws std::runtime_error on a view ray with no change in
// depth.
CascadeSlice slice_corners(
    const Mat4& inv_projection, const Mat4& inv_view, float start, float end
) {
    CascadeSlice slice;

    // Bits 0 and 1 of the corner pick its side of the view, bit 2 its near or far end.
    for (int c = 0; c < 8; ++c) {
        const float x = (c & 1) ? 1.f : -1.f;
        const float y = (c & 2) ? 1.f : -1.f;

        const auto a = unproject(inv_projection, x, y, -.5f);
        const auto b = unproject(inv_projection, x, y, .5f);
        const float z = -((c & 4) ? end : start);

        // A view ray with no change in depth cannot be cut at a distance.
        if (std::abs(b[2] - a[2]) < 1e-8f) {
            throw std::runtime_error("invalid shadow camera depth");
        }

        Vec3 p;

        // Move along the ray through a and b to view depth z.
        for (int k = 0; k < 3; ++k) {
            p[k] = a[k] + (b[k] - a[k]) * (z - a[2]) / (b[2] - a[2]);
        }

        slice.corners[c] = transform_point(inv_view, p);

        // The slice's centre is the mean of its corners.
        for (int k = 0; k < 3; ++k) {
            slice.centre[k] += slice.corners[c][k] / 8;
        }
    }

    return slice;
}

// Returns the distance from the slice's centre to its farthest corner, rounded up to a
// sixteenth.
float slice_radius(const CascadeSlice& slice) {
    float radius = 0;

    // The radius reaches the farthest corner from the centre.
    for (auto p : slice.corners) {
        // The corner relative to the centre.
        for (int k = 0; k < 3; ++k) {
            p[k] -= slice.centre[k];
        }

        radius = std::max(radius, std::sqrt(dot(p, p)));
    }

    return std::ceil(radius * 16) / 16;
}

// Returns the light-depth range (near, far) of a cascade around `light_centre` with `radius`,
// widened to take in the caster box `low` to `high` when it is not empty, with 32 units of margin
// each way.
std::array<float, 2> caster_depth_range(
    const Mat4& basis, const Vec3& light_centre, float radius, Vec3 low, Vec3 high
) {
    float zmin = light_centre[2] - radius - 32;
    float zmax = light_centre[2] + radius + 32;

    // Widen the depth range to take in every caster, when the caster box is not empty.
    if (low[0] <= high[0]) {
        // Each corner of the caster box, with a margin of 32 units.
        for (int c = 0; c < 8; ++c) {
            Vec3 p;

            // Bit k of the corner number picks the high or low side on axis k.
            for (int k = 0; k < 3; ++k) {
                p[k] = (c & (1 << k)) ? high[k] : low[k];
            }

            const float z = transform_point(basis, p)[2];

            zmin = std::min(zmin, z - 32);
            zmax = std::max(zmax, z + 32);
        }
    }

    return {zmin, zmax};
}

// Returns the orthographic projection, in light space, of the square `radius` each way around
// `light_centre` and the light-depth range `depth` (near, far).
Mat4 cascade_ortho(const Vec3& light_centre, float radius, std::array<float, 2> depth) {
    const float zmin = depth[0];
    const float zmax = depth[1];
    Mat4 ortho = identity();

    ortho[0] = ortho[5] = 1 / radius;
    ortho[12] = -light_centre[0] / radius;
    ortho[13] = -light_centre[1] / radius;
    ortho[10] = 2 / (zmax - zmin);
    ortho[14] = -(zmax + zmin) / (zmax - zmin);

    return ortho;
}
}  // namespace

bool receivers_inside(
    const std::array<renderer::Vec3, 8>& corners,
    const SunCascades::CasterVolume& volume,
    const renderer::Mat4& matrix
) {
    // An empty volume holds nothing.
    if (volume.plane_count == 0) {
        return false;
    }

    // The margin in the map's units: its x row's length is one over its radius.
    const float scale = std::hypot(matrix[0], matrix[4], matrix[8]);
    const float edge = 1 - volume.margin * scale;

    // Every corner must pass both tests.
    for (const auto& p : corners) {
        const auto ndc = renderer::transform_point(matrix, p);

        // The corner must sit inside the map's square by the margin.
        if (!(std::abs(ndc[0]) <= edge && std::abs(ndc[1]) <= edge)) {
            return false;
        }

        // The corner must sit inside each plane by the margin.
        for (unsigned i = 0; i < volume.plane_count; ++i) {
            const auto& plane = volume.planes[i];

            // Less than the margin inside means its casters may be cut off.
            if (plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3] < volume.margin) {
                return false;
            }
        }
    }

    return true;
}

// A bit-identical projection preserves the map's own sampling bounds. The previous caster
// hull still has to supply the whole filter footprint of the current receiver slice.
bool near_receivers_inside(
    const std::array<renderer::Vec3, 8>& corners,
    const SunCascades::CasterVolume& volume,
    const renderer::Mat4& drawn_matrix,
    const renderer::Mat4& matrix
) {
    if (volume.plane_count == 0 || drawn_matrix != matrix) {
        return false;
    }

    for (const auto& corner : corners) {
        for (unsigned i = 0; i < volume.plane_count; ++i) {
            const auto& p = volume.planes[i];

            if (!(p[0] * corner[0] + p[1] * corner[1] + p[2] * corner[2] + p[3] >= volume.margin)) {
                return false;
            }
        }
    }

    return true;
}

// NOLINTNEXTLINE(readability-function-size): public API with nine inputs, kept for its callers
SunCascades sun_cascades(
    const renderer::Camera& camera,
    renderer::Vec3 direction,
    renderer::Vec3 low,
    renderer::Vec3 high,
    float distance,
    renderer::ShadowQuality quality,
    float far_slack,
    unsigned count,
    unsigned first_resolution
) {
    using namespace renderer;

    // The cascades must fit the resolution table, reach past 1 unit and have a light direction.
    if (first_resolution >= kSunCascades || count == 0 || count > kSunCascades - first_resolution
        || !std::isfinite(distance) || distance <= 1 || !std::isfinite(dot(direction, direction))
        || dot(direction, direction) < 1e-8f) {
        throw std::runtime_error("invalid sun shadow configuration");
    }

    auto projection = camera.unjittered_projection.value_or(camera.projection);

    if (camera.unjittered_projection) {
        // Fit the union of all temporal sample frusta before the usual shadow filter padding.
        // Clip-space scaling expands the base frustum for both perspective and orthographic views.
        auto expansion = identity();

        expansion[0] = 1.f / (1.f + camera.temporal_jitter_margin[0]);
        expansion[5] = 1.f / (1.f + camera.temporal_jitter_margin[1]);
        projection = multiply(expansion, projection);
    }

    const auto inv_projection = inverse(projection);
    const auto inv_view = inverse(camera.view);
    SunCascades result;

    result.travel_direction = normalize(direction);
    result.near_distance =
        std::clamp(-unproject(inv_projection, 0, 0, 1)[2], 0.05f, distance * 0.1f);
    const auto basis = look_along(
        {0, 0, 0},
        direction,
        std::abs(result.travel_direction[2]) > .95f ? Vec3{0, 1, 0} : Vec3{0, 0, 1}
    );
    float previous = result.near_distance;

    // Fit each cascade in turn, nearest first.
    for (unsigned i = 0; i < count; ++i) {
        const float fraction = static_cast<float>(i + 1) / static_cast<float>(count);

        result.ends[i] = cascade_end(result.near_distance, distance, fraction);
        // Include the preceding cascade's transition region in this fit.
        const float start =
            i ? previous - 0.1f * (previous - (i > 1 ? result.ends[i - 2] : result.near_distance))
              : previous;
        const auto slice = slice_corners(inv_projection, inv_view, start, result.ends[i]);
        float radius = slice_radius(slice);

        const int resolution =
            kSunResolutions[first_resolution + i] / shadow_resolution_divisor(quality);
        radius *= static_cast<float>(resolution)
                  / static_cast<float>(resolution - 6);  // snapping + filtered PCF margin
        auto light_centre = transform_point(basis, slice.centre);
        const float texel = 2 * radius / static_cast<float>(resolution);
        // PCF reaches two texels on each axis, or sqrt(8) diagonally. The normal
        // offset adds up to one more texel (at least 0.025 world units).
        const float margin = 4 * texel + 0.05f;

        result.casters[i] =
            caster_volume(slice.corners, basis, margin + (i >= 1 ? far_slack * radius : 0.f));
        result.casters[i].margin = margin;
        result.corners[i] = slice.corners;

        // Snap the centre to whole texels across the light, so the map does not shimmer.
        for (int k = 0; k < 2; ++k) {
            light_centre[k] = std::round(light_centre[k] / texel) * texel;
        }

        const auto depth = caster_depth_range(basis, light_centre, radius, low, high);

        result.matrices[i] = multiply(cascade_ortho(light_centre, radius, depth), basis);
        previous = result.ends[i];
    }

    return result;
}
}  // namespace openrac::scene
