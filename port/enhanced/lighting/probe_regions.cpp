// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The probe regions (probe_regions.h): the region distance and frustum tests, the selector that
// keeps the regions near the camera, and sampling across regions.

#include "enhanced/lighting/probe_regions.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace openrac::lighting {
float probe_region_distance(const ProbeGrid& grid, Float3 point) {
    float squared = 0;

    // Relative to the origin.
    for (unsigned a = 0; a < 3; ++a) {
        point[a] -= grid.origin[a];
    }

    point = grid.frame.to_local(point);

    // Check each axis.
    for (unsigned a = 0; a < 3; ++a) {
        // A non-finite point is infinitely far.
        if (!std::isfinite(point[a])) {
            return std::numeric_limits<float>::infinity();
        }

        const float end = grid.spacing[a] * float(grid.dimensions[a] - 1);
        const float d = std::max({-point[a], point[a] - end, 0.0f});

        squared += d * d;
    }

    return std::sqrt(squared);
}

bool probe_region_in_frustum(const ProbeGrid& grid, const std::array<float, 16>& clip) {
    // A bad camera keeps every region.
    if (!std::all_of(clip.begin(), clip.end(), [](float x) { return std::isfinite(x); })) {
        return true;  // Invalid camera: do not demote arbitrary regions.
    }

    // GL clip bounds are -w..w, also when the depth row is reversed.
    // Reject only if the entire box is outside a plane, never by its centre.
    for (unsigned axis = 0; axis < 3; ++axis) {
        // Test both planes of the axis.
        for (const float sign : {-1.0f, 1.0f}) {
            float maximum = clip[15] + sign * clip[12 + axis];
            Float3 normal{};

            // The plane's normal.
            for (unsigned a = 0; a < 3; ++a) {
                normal[a] = clip[4 * a + 3] + sign * clip[4 * a + axis];
                maximum += normal[a] * grid.origin[a];
            }

            normal = grid.frame.to_local(normal);

            // The box's farthest corner.
            for (unsigned a = 0; a < 3; ++a) {
                maximum +=
                    std::max(0.f, normal[a]) * grid.spacing[a] * float(grid.dimensions[a] - 1);
            }

            // Wholly outside one plane is culled.
            if (maximum < -1e-4f) {
                return false;
            }
        }
    }

    return true;
}

namespace {
// A region in range, with its rank and the weight it fades towards.
struct Candidate {
    std::tuple<bool, float, int> rank;  // Offscreen, distance less hysteresis, region index.
    float target;                       // Weight to fade towards.
};

// The best regions in range, best first.
struct Candidates {
    std::array<Candidate, kDenseProbeSlots> best{};  // The regions kept.
    std::size_t count = 0;                           // How many of `best` are set.

    // Returns the regions kept.
    [[nodiscard]] std::span<const Candidate> kept() const { return std::span(best).first(count); }
};

// Returns the best regions in range of `camera`, in the same order as a full sort.
Candidates rank_regions(
    const ProbeRegionSelector& selector,
    std::span<const ProbeGrid> regions,
    Float3 camera,
    const std::array<float, 16>* world_to_clip
) {
    Candidates result;
    auto& candidates = result.best;
    auto end = candidates.begin();

    // Rank each region in range.
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const float distance = probe_region_distance(regions[i], camera);

        // Regions past the fade are skipped.
        if (distance >= selector.fade_distance) {
            continue;
        }

        const float t = std::clamp(
            (selector.fade_distance - distance) / (selector.fade_distance - selector.full_distance),
            0.0f,
            1.0f
        );
        const bool resident =
            std::any_of(selector.slots.begin(), selector.slots.end(), [&](const auto& s) {
                return s.region == static_cast<int>(i);
            });
        const bool offscreen =
            world_to_clip && !probe_region_in_frustum(regions[i], *world_to_clip);
        const Candidate candidate{
            {offscreen, distance - (resident ? selector.hysteresis : 0), static_cast<int>(i)},
            t * t * (3 - 2 * t)
        };
        // Keep only the best three regions in the same order as the full sort.
        const auto position = std::lower_bound(
            candidates.begin(), end, candidate, [](const Candidate& a, const Candidate& b) {
                return a.rank < b.rank;
            }
        );

        // Regions not wanted are skipped.
        if (position == candidates.end()) {
            continue;
        }

        // Include it.
        if (end != candidates.end()) {
            ++end;
        }

        std::move_backward(position, end - 1, end);
        *position = candidate;
    }

    result.count = static_cast<std::size_t>(end - candidates.begin());

    return result;
}

// Fades each held slot towards its region's target by `step`, freeing faded unwanted slots.
void fade_slots(ProbeRegionSelector& selector, const Candidates& candidates, float step) {
    const auto kept = candidates.kept();

    // Fade each slot.
    for (auto& slot : selector.slots) {
        // Empty slots are skipped.
        if (slot.region < 0) {
            continue;
        }

        const auto wanted = std::find_if(kept.begin(), kept.end(), [&](const Candidate& c) {
            return std::get<2>(c.rank) == slot.region;
        });
        const float target = wanted == kept.end() ? 0 : wanted->target;

        slot.weight += std::clamp(target - slot.weight, -step, step);

        // A faded unwanted slot is freed.
        if (slot.weight <= 0 && wanted == kept.end()) {
            slot = {};
        }
    }
}

// Puts each wanted region not yet held into a free slot, at most `step` in.
void fill_slots(ProbeRegionSelector& selector, const Candidates& candidates, float step) {
    // Add each wanted region.
    for (const auto& candidate : candidates.kept()) {
        const int id = std::get<2>(candidate.rank);

        // Regions already in a slot are skipped.
        if (std::any_of(selector.slots.begin(), selector.slots.end(), [&](const auto& s) {
                return s.region == id;
            })) {
            continue;
        }

        const auto empty =
            std::find_if(selector.slots.begin(), selector.slots.end(), [](const auto& s) {
                return s.region < 0;
            });

        // Use a free slot.
        if (empty != selector.slots.end()) {
            *empty = {id, std::min(candidate.target, step)};
        }
    }
}
}  // namespace

void ProbeRegionSelector::update(
    std::span<const ProbeGrid> regions,
    Float3 camera,
    float seconds,
    const std::array<float, 16>* world_to_clip
) {
    // The fade settings must be in range.
    if (!(full_distance >= 0 && fade_distance > full_distance && fade_seconds > 0 && hysteresis >= 0
          && std::isfinite(seconds) && seconds >= 0)) {
        throw std::runtime_error("invalid probe region fade settings");
    }

    const auto candidates = rank_regions(*this, regions, camera, world_to_clip);
    const float step = std::min(seconds / fade_seconds, 1.0f);

    fade_slots(*this, candidates, step);
    fill_slots(*this, candidates, step);
}

namespace {
// The dense regions' weighted samples at a receiver, summed.
struct DenseSum {
    ProbeSample local{};  // Weighted sum of the samples.
    float total = 0;      // Sum of the weights.

    // Returns the sum divided by the total weight.
    [[nodiscard]] ProbeSample normalised() const {
        ProbeSample result = local;

        // Normalise each channel.
        for (auto& e : result.irradiance) {
            e /= total;
        }

        result.weight /= total;
        result.confidence /= total;
        result.coverage /= total;

        return result;
    }
};

// Sums the samples of the dense regions with weight, each weighted by its fade, its boundary and
// its support.
DenseSum sum_regions(
    std::span<const WeightedProbeRegion> regions, Float3 p, Float3 n, ProbeReceiverBias bias
) {
    DenseSum sum;

    // Blend each region.
    for (const auto& region : regions) {
        // Empty or faded regions are skipped.
        if (!region.volume || region.weight <= 0) {
            continue;
        }

        // Valid but occluded local support stays dark, never bright coarse GI.
        const auto sample = sample_local_probes(*region.volume, p, n, bias.normal, bias.view);

        // Regions without a sample are skipped.
        if (!sample) {
            continue;
        }

        const float w = std::clamp(region.weight, 0.0f, 1.0f)
                        * probe_boundary_weight(region.volume->grid, p)
                        * probe_support_weight(sample->coverage);

        // Weigh each channel.
        for (unsigned a = 0; a < 3; ++a) {
            sum.local.irradiance[a] += sample->irradiance[a] * w;
        }

        sum.local.weight += sample->weight * w;
        sum.local.confidence += sample->confidence * w;
        sum.local.coverage += sample->coverage * w;
        sum.total += w;
    }

    return sum;
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): six inputs, a public API the viewer and tests call
std::optional<ProbeSample> sample_probe_regions(
    const ProbeVolume& coarse,
    std::span<const WeightedProbeRegion> regions,
    Float3 p,
    Float3 n,
    ProbeReceiverBias bias,
    ProbeRegionSupport* support
) {
    // Reset the support.
    if (support) {
        *support = {};
    }

    // Active regions are capped.
    if (regions.size() > kDenseProbeSlots) {
        throw std::runtime_error("too many active probe regions");
    }

    auto base = sample_probes(coarse, p, n, bias.normal, bias.view);
    const auto dense = sum_regions(regions, p, n, bias);

    // Without dense weight, the base sample.
    if (dense.total <= 0) {
        // Report sparse support.
        if (support) {
            support->sparse = base ? 1.0f : 0.0f;
        }

        return base;
    }

    const auto local = dense.normalised();

    // Without the base, the dense sample.
    if (!base) {
        // Report dense support.
        if (support) {
            support->dense = 1;
        }

        return local;
    }

    const float blend = std::min(dense.total, 1.0f);

    // Report both.
    if (support) {
        *support = {blend, 1 - blend};
    }

    // Blend each channel.
    for (unsigned a = 0; a < 3; ++a) {
        base->irradiance[a] = base->irradiance[a] * (1 - blend) + local.irradiance[a] * blend;
    }

    base->weight = base->weight * (1 - blend) + local.weight * blend;
    base->confidence = base->confidence * (1 - blend) + local.confidence * blend;
    base->coverage = base->coverage * (1 - blend) + local.coverage * blend;

    return base;
}
}  // namespace openrac::lighting
