// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GI that reflection captures sample: a spatial lookup over the decoded GI volumes, with coarse
// bins that limit which regions the CPU scores.

#pragma once
#include <map>

#include "common/profiler.h"
#include "enhanced/lighting/bake_math.h"
#include "enhanced/lighting/environment_bake.h"
#include "enhanced/lighting/probe_regions.h"

namespace openrac::lighting::bake_detail {
// Coarse bins restrict CPU region selection without changing its boundary score or stable ties.
class CaptureGi {
public:
    // Builds the spatial lookup once for an immutable set of decoded GI volumes.
    explicit CaptureGi(std::span<const ProbeVolume> volumes) : m_volumes(volumes) {
        const profiling::Zone timing("Index GI field");

        // Index each dense volume.
        for (unsigned i = 1; i < volumes.size(); ++i) {
            index_volume(i);
        }
    }

    // Same three highest supported interior-boundary scores as the shader, without camera culling.
    std::optional<ProbeSample> sample_result(
        Float3 p,
        Float3 n,
        Float3 view,
        const EnvironmentBakeSettings& options,
        ProbeRegionSupport* support = nullptr
    ) const {
        std::array<WeightedProbeRegion, kDenseProbeSlots> selected{};
        const auto view_offset = mul(view, options.view_bias);

        // Rank the volumes in the point's bin.
        if (const auto found = m_bins.find(bin(p)); found != m_bins.end()) {
            // First by score, then by support if the slots overflow.
            for (const bool rank_by_support : {false, true}) {
                const SampleQuery query{p, n, options, view_offset};

                // Without overflow the first ranking is enough.
                if (!rank(found->second, query, rank_by_support, selected)) {
                    break;
                }
            }
        }

        return sample_probe_regions(
            m_volumes[0], selected, p, n, {options.normal_bias, view_offset}, support
        );
    }

    // Returns the GI irradiance at `p` facing `n`, seen from `view`.
    [[nodiscard]] Float3 sample(
        Float3 p, Float3 n, Float3 view, const EnvironmentBakeSettings& options
    ) const {
        const auto value = sample_result(p, n, view, options);

        return value ? value->irradiance : Float3{};
    }

private:
    // Where and how a sample ranks the volumes.
    struct SampleQuery {
        Float3 p;                                // Sample point.
        Float3 n;                                // Its normal.
        const EnvironmentBakeSettings& options;  // Biases.
        Float3 view_offset;                      // View bias offset.
    };

    // Ranks volumes `ids` at the query into `selected`, by score or, with `rank_by_support`, by
    // support too. Returns true when the score ranking overflowed the slots.
    bool rank(
        const std::vector<unsigned>& ids,
        const SampleQuery& query,
        bool rank_by_support,
        std::array<WeightedProbeRegion, kDenseProbeSlots>& selected
    ) const {
        const auto& [p, n, options, view_offset] = query;

        selected = {};
        std::array<float, kDenseProbeSlots> scores{};
        bool overflow = false;

        // Each volume of the bin.
        for (const unsigned id : ids) {
            const auto& volume = m_volumes[id];
            const auto& spacing = volume.grid.spacing;

            float score =
                probe_boundary_weight(volume.grid, p) / (spacing[0] * spacing[1] * spacing[2]);

            // Zero scores are skipped.
            if (score <= 0) {
                continue;
            }

            // A full set of slots overflows.
            if (!rank_by_support && selected.back().volume) {
                overflow = true;
                break;
            }

            // Scores below the last slot are skipped.
            if (score <= scores.back()) {
                continue;
            }

            // Support ranking weighs in the probe support.
            if (rank_by_support) {
                score *= probe_support_weight(
                    probe_grid_support(volume, p, n, options.normal_bias, view_offset)
                );
            }

            insert(selected, scores, score, volume);
        }

        return overflow;
    }

    // Each volume contributes its stable ID to the bins intersecting its nominal bounds.
    void index_volume(unsigned id) {
        const auto& grid = m_volumes[id].grid;
        Float3 minimum = grid.origin;
        Float3 maximum = grid.origin;

        // Each corner of the grid.
        for (unsigned corner = 0; corner < 8; ++corner) {
            Float3 local{};

            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                local[a] = corner & (1u << a) ? grid.spacing[a] * float(grid.dimensions[a] - 1) : 0;
            }

            const auto world = add(grid.origin, grid.frame.to_world(local));

            // Grow the bounds per axis.
            for (unsigned a = 0; a < 3; ++a) {
                minimum[a] = std::min(minimum[a], world[a]);
                maximum[a] = std::max(maximum[a], world[a]);
            }
        }

        const auto lo = bin(minimum);
        const auto hi = bin(maximum);

        // Add the volume to every bin it covers.
        for (int z = lo[2]; z <= hi[2]; ++z) {
            // Each row.
            for (int y = lo[1]; y <= hi[1]; ++y) {
                // Each column.
                for (int x = lo[0]; x <= hi[0]; ++x) {
                    m_bins[{x, y, z}].push_back(id);
                }
            }
        }
    }

    // Insertion preserves runtime region-ID tie breaking while retaining only three contributors.
    static void insert(
        std::array<WeightedProbeRegion, kDenseProbeSlots>& selected,
        std::array<float, kDenseProbeSlots>& scores,
        float score,
        const ProbeVolume& volume
    ) {
        // Find the slot to insert at.
        for (unsigned slot = 0; slot < selected.size(); ++slot) {
            // Lower slots are skipped.
            if (score <= scores[slot]) {
                continue;
            }

            // Shift the rest down.
            for (unsigned move = kDenseProbeSlots - 1; move > slot; --move) {
                scores[move] = scores[move - 1];
                selected[move] = selected[move - 1];
            }

            scores[slot] = score;
            selected[slot] = {&volume, 1};
            return;
        }
    }

    // Fixed spatial bins are a lookup acceleration, unrelated to either probe spacing.
    static std::array<int, 3> bin(Float3 p) {
        constexpr float kBinSize = 32;

        return {
            int(std::floor(p[0] / kBinSize)),
            int(std::floor(p[1] / kBinSize)),
            int(std::floor(p[2] / kBinSize))
        };
    }

    std::span<const ProbeVolume> m_volumes;  // The GI volumes; owned by the caller.
    // Volumes per spatial bin.
    std::map<std::array<int, 3>, std::vector<unsigned>> m_bins;
};

}  // namespace openrac::lighting::bake_detail
