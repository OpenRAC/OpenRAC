// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fits the profile's GI coverage hints to the level (coverage_hints.h).

#include "polaris/enhanced/tools/baker/planning/coverage_hints.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <utility>

#include "polaris/enhanced/lighting/interior_inference_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/sources/interior_inputs.h"

namespace openrac::lighting {
namespace {
using interiors::detail::add;
using interiors::detail::length;
using interiors::detail::mul;
using interiors::detail::Scene;
using interiors::detail::sub;

// Bound the search to local collision. An absent wall is reported at the first open slice.
constexpr float kWallSearch = 32;
constexpr unsigned kSpokes = 16;
constexpr unsigned kMaxSlices = 512;
constexpr float kSpokeAngle = 2 * std::numbers::pi_v<float> / kSpokes;

Float3 spoke_direction(unsigned index) {
    const float angle = static_cast<float>(index) * kSpokeAngle;

    return {std::cos(angle), std::sin(angle), 0};
}

// An isolated ray can leave through a doorway. Use the chord between its two wall contacts.
float inferred_wall_distance(const std::array<float, kSpokes>& wall, unsigned index) {
    const float left = wall[(index + kSpokes - 1) % kSpokes];
    const float right = wall[(index + 1) % kSpokes];

    // Infer a missing wall only when both neighbours hit and agree within a factor of two.
    if (left == 0 || right == 0 || std::max(left, right) > 2 * std::min(left, right)) {
        return 0;
    }

    const float chord = 2 * std::cos(kSpokeAngle) * left * right / (left + right);

    return wall[index] == 0 || wall[index] > 1.5f * chord ? chord : 0;
}

float finite_number(const json::Value& value) {
    const auto number = static_cast<float>(value.number());

    // A value must be a finite number.
    if (!value.is_number() || !std::isfinite(number)) {
        throw std::runtime_error("GI hint coordinates and spacing must be finite numbers");
    }

    return number;
}

Float3 endpoint(const json::Value& value) {
    // An endpoint has three coordinates.
    if (value.items().size() != 3) {
        throw std::runtime_error("GI hint endpoints need three coordinates");
    }

    return {finite_number(value[0]), finite_number(value[1]), finite_number(value[2])};
}

struct ShaftHint {
    Float3 start, end;
    float horizontal_spacing, vertical_spacing;
};

ShaftHint read_hint(const json::Value& hint) {
    auto a = endpoint(hint["start"]);
    auto b = endpoint(hint["end"]);
    const float xy = finite_number(hint["horizontal_spacing"]);
    const float z = finite_number(hint["vertical_spacing"]);

    // The lower endpoint comes first.
    if (a[2] > b[2]) {
        std::swap(a, b);
    }

    const auto axis = sub(b, a);
    const float height = axis[2];
    const float distance = length(axis);

    // Spacing must be positive and the endpoints apart in height.
    if (xy <= 0 || z <= 0 || height < .05f || !std::isfinite(distance)) {
        throw std::runtime_error("GI hints need positive spacing and separate endpoint heights");
    }

    return {a, b, xy, z};
}

// Returns the distance to the wall along each spoke from `centre`; 0 where none is found.
std::array<float, kSpokes> spoke_walls(const Scene& collision, Float3 centre) {
    std::array<float, kSpokes> walls{};

    // Find the wall along each spoke.
    for (unsigned spoke = 0; spoke < kSpokes; ++spoke) {
        const auto hit = collision.hit(centre, spoke_direction(spoke), kWallSearch);

        // Record the wall's distance.
        if (hit.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
            walls[spoke] = hit.ray.tfar;
        }
    }

    return walls;
}

// Adds the inside wall samples of the slice at `centre` to `result` and grows the XY `box` (low,
// high) over its walls. False, with the issue in `result`, when the shaft is open there.
bool fit_walls(
    const Scene& collision, Float3 centre, GiHintFit& result, std::array<Float3, 2>& box
) {
    const auto walls = spoke_walls(collision, centre);

    // Each spoke needs a wall, found or inferred.
    for (unsigned spoke = 0; spoke < kSpokes; ++spoke) {
        const float inferred = inferred_wall_distance(walls, spoke);
        const float wall_distance = inferred > 0 ? inferred : walls[spoke];

        // An open shaft cannot be fitted.
        if (wall_distance == 0) {
            result.issue = "The shaft wall is open or could not be found within 32 units.";
            result.issue_position = centre;
            return false;
        }

        result.inferred_wall_samples += inferred > 0;
        const auto direction = spoke_direction(spoke);
        const auto wall = add(centre, mul(direction, wall_distance));
        const float inside = std::max(wall_distance - .05f, wall_distance * .5f);

        result.samples.push_back({add(centre, mul(direction, inside)), mul(direction, -1)});

        // Grow the box over the walls.
        for (unsigned dim = 0; dim < 2; ++dim) {
            box[0][dim] = std::min(box[0][dim], wall[dim]);
            box[1][dim] = std::max(box[1][dim], wall[dim]);
        }
    }

    return true;
}

// Samples the shaft of `hint` at each height slice, `inset` from its ends, adding the samples to
// `result` and growing `box` (low, high) over the walls. False, with the issue in `result`, when
// the shaft is open.
bool fit_slices(
    const Scene& collision,
    const ShaftHint& hint,
    float inset,
    GiHintFit& result,
    std::array<Float3, 2>& box
) {
    const auto [a, b, xy, z] = hint;
    const auto axis = sub(b, a);
    const float distance = length(axis);
    const float slice_count = std::ceil(distance / std::min(z * .5f, 2.0f)) + 1;

    // Sample the shaft at each slice.
    for (unsigned slice = 0; slice < static_cast<unsigned>(slice_count); ++slice) {
        const float fraction = float(slice) / (slice_count - 1);

        const auto centre =
            add(a, mul(axis, std::lerp(inset / distance, 1 - inset / distance, fraction)));
        result.samples.push_back({centre, {0, 0, 1}});

        // An open slice ends the fit.
        if (!fit_walls(collision, centre, result, box)) {
            return false;
        }
    }

    return true;
}

// Sizes `grid` around the centre of the shaft from `a` to `b` so it covers `box` (low, high) at
// its spacing. False, with the issue in `result`, when it exceeds `max_probes`.
bool size_grid(
    ProbeGrid& grid,
    const ShaftHint& hint,
    const std::array<Float3, 2>& box,
    std::size_t max_probes,
    GiHintFit& result
) {
    const auto& a = hint.start;
    const auto& b = hint.end;
    double count = 1;

    // Size the grid around the shaft's centre.
    for (unsigned dim = 0; dim < 3; ++dim) {
        const float centre = std::midpoint(a[dim], b[dim]);
        const float step = grid.spacing[dim];
        const double lower = std::max(1.0, std::ceil((double(centre) - box[0][dim]) / step + .5));
        const double upper = std::max(1.0, std::ceil((box[1][dim] - double(centre)) / step + .5));

        count *= lower + upper + 1;

        // The grid must fit the region's probe budget.
        if (count > static_cast<double>(max_probes)) {
            result.issue = "The inferred grid exceeds the per-region probe budget.";
            return false;
        }

        grid.origin[dim] = static_cast<float>(centre - lower * step);
        grid.dimensions[dim] = static_cast<unsigned>(lower + upper + 1);
    }

    return true;
}

// Fits a probe grid of `grid`'s other settings around the shaft of `hint` in `collision`, within
// `max_probes`; the result carries the grid, or the issue that stopped the fit.
GiHintFit fit_hint(
    const ShaftHint& hint, const Scene* collision, ProbeGrid grid, std::size_t max_probes
) {
    const auto [a, b, xy, z] = hint;
    const auto axis = sub(b, a);
    const float distance = length(axis);
    GiHintFit result;

    // Without collision the hint cannot be fitted.
    if (!collision) {
        result.issue = "Collision geometry is unavailable.";
        return result;
    }

    const float slice_count = std::ceil(distance / std::min(z * .5f, 2.0f)) + 1;

    // Too many slices is an error the hint reports.
    if (slice_count > kMaxSlices) {
        result.issue = "Too many height samples. Split the hint or increase vertical spacing.";
        return result;
    }

    const float inset = std::min(.1f, distance * .2f);
    const auto path_hit = collision->hit(a, mul(axis, 1 / distance), distance - inset, inset);

    // The line between the endpoints must be clear.
    if (path_hit.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
        result.issue = "Collision blocks the line between the endpoints.";
        result.issue_position = add(a, mul(axis, path_hit.ray.tfar / distance));
        return result;
    }

    grid.spacing = {xy, xy, z};
    grid.frame = {};
    std::array<Float3, 2> box{a, b};

    // The box starts at the endpoints.
    for (unsigned dim = 0; dim < 2; ++dim) {
        box[0][dim] = std::min(a[dim], b[dim]);
        box[1][dim] = std::max(a[dim], b[dim]);
    }

    // An open shaft has no grid.
    if (!fit_slices(*collision, hint, inset, result, box)) {
        return result;
    }

    result.samples.push_back({a, {0, 0, 1}});
    result.samples.push_back({b, {0, 0, -1}});

    // A grid over the budget has no grid.
    if (!size_grid(grid, hint, box, max_probes, result)) {
        return result;
    }

    grid.max_distance = 1.5f * length(grid.spacing);
    grid.validate();
    result.grid = std::move(grid);

    return result;
}

// Bounds both the input profile and standalone batch requests.
void validate_hint_list(const json::Value& hints) {
    // The hints are a list of at most 1024.
    if (!hints.is_null() && (!hints.is_array() || hints.items().size() > 1024)) {
        throw std::runtime_error("GI coverage hints must be an array of at most 1024 entries");
    }
}
}  // namespace

void validate_gi_hints(const json::Value& hints) {
    validate_hint_list(hints);

    // Each hint must read.
    for (const auto& hint : hints.items()) {
        read_hint(hint);
    }
}

std::vector<GiHintFit> fit_gi_hints(
    const json::Value& hints,
    const std::filesystem::path& level,
    const ProbeGrid& base,
    std::size_t max_probes,
    std::size_t available_regions
) {
    validate_hint_list(hints);

    // No hints, no fits.
    if (hints.items().empty()) {
        return {};
    }

    auto triangles = load_coverage_collision(level);
    std::unique_ptr<Scene> collision;

    // Only support triangles are collision.
    if (triangles) {
        std::erase_if(*triangles, [](const auto& triangle) { return !triangle.support; });

        // The scene is built only from a non-empty set.
        if (!triangles->empty()) {
            collision = std::make_unique<Scene>(*triangles);
        }
    }

    std::vector<GiHintFit> results;

    // Fit each hint.
    for (const auto& hint : hints.items()) {
        auto fit = fit_hint(read_hint(hint), collision.get(), base, max_probes);

        fit.request = bake_json::object_value(
            {{"start", hint["start"]},
             {"end", hint["end"]},
             {"horizontal_spacing", hint["horizontal_spacing"]},
             {"vertical_spacing", hint["vertical_spacing"]}}
        );

        // Without free regions the grid is dropped.
        if (fit.grid && available_regions == 0) {
            fit.grid.reset();
            fit.issue = "The level has reached its dense region limit.";
        }

        // A grid takes a region.
        if (fit.grid) {
            --available_regions;
        } else {
            std::vector<GiHintSample>{}.swap(fit.samples);
        }

        results.push_back(std::move(fit));
    }

    return results;
}
}  // namespace openrac::lighting
