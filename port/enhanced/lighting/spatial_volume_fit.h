// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fits GI and reflection volumes to the basins of the spatial watershed, within the format's volume
// and probe budgets.

#pragma once
#include "enhanced/lighting/bake_workers.h"
#include "enhanced/lighting/spatial_watershed.h"

namespace openrac::lighting::bake_detail {
// What a fit is for: reflection boxes or GI grids.
enum class SpatialVolumeKind {
    Reflection,
    Gi
};

// The limits of a volume fit.
struct SpatialVolumeFitSettings {
    SpatialVolumeKind kind = SpatialVolumeKind::Reflection;  // What the boxes are for.
    // Probe spacing per axis.
    Float3 spacing{2.6666667f, 2.6666667f, 2.6666667f};
    // Margin around the cells, and the longest side.
    float padding = .75f;
    float maximum_extent = 48;
    // Most probes per axis, and most boxes per basin.
    unsigned maximum_dimension = 16;
    unsigned maximum_parts = 16;
    // Zero uses the format's volume limit. GI can also use zero for maximum_parts
    // to let each basin use the level budget after reserving a grid per other basin.
    unsigned maximum_volumes = 0;
    float volume_cost = 32;  // Score cost of each extra box.
};

// One fitted box.
struct SpatialFittedVolume {
    unsigned basin = 0;  // Basin it belongs to.
    ProbeFrame frame;    // Orientation of the box.
    // Corner, size and a central point of the box.
    Float3 origin{};
    Float3 extent{};
    Float3 representative{};
    // Probes per axis.
    std::array<unsigned, 3> dimensions{};
    std::vector<unsigned> cells;  // Cells it covers.
    // Fit score, box volume, volume over other basins, and volume over open cells.
    double score = 0;
    double volume = 0;
    double foreign_volume = 0;
    double occupied_volume = 0;
    bool feasible = false;      // True when it fits the limits.
    float coverage_growth = 1;  // Height scale from the coverage pass.
};

// The fitted boxes of a whole field.
struct SpatialVolumePlan {
    SpatialVolumeFitSettings settings;         // Settings used.
    std::vector<SpatialFittedVolume> volumes;  // Every box.
    // Cells covered, cells left out, and boxes over the limits.
    unsigned covered = 0;
    unsigned uncovered = 0;
    unsigned over_budget = 0;
    // One box per basin, and the fitted boxes, by volume.
    double single_box_volume = 0;
    double fitted_volume = 0;
    std::uint64_t estimated_probes = 0;  // Probes the boxes need.
    // True when there are more boxes than the format allows.
    bool volume_limit_exceeded = false;
};

// Geometry shared by the GI and reflection fits. Tiled graphs materialize neighbour
// IDs once so fitting can traverse them without reading the link apertures.
class SpatialVolumeFitData {
public:
    // Prepares `field` for fitting; the field must outlive this object.
    explicit SpatialVolumeFitData(const SpatialWatershed& field);

    // Returns the field.
    [[nodiscard]] const SpatialWatershed& field() const { return m_field; }

    // Returns the cells linked to `cell`.
    [[nodiscard]] auto neighbours(unsigned cell) const {
        const bool direct = !m_neighbours.empty();

        const auto range = direct ? std::span<const unsigned>(m_neighbours)
                                        .subspan(
                                            m_field.offsets[cell],
                                            m_field.offsets[cell + 1] - m_field.offsets[cell]
                                        )
                                  : m_field.incident_links(cell);
        return range | std::views::transform([this, cell, direct](unsigned index) {
                   return direct ? index : m_field.link(index).other(cell);
               });
    }

    // Returns the cells in fitting order.
    [[nodiscard]] std::span<const unsigned> sorted_cells() const { return m_sorted; }

    // Returns the weight of each cell.
    [[nodiscard]] std::span<const float> cell_weights() const { return m_weights; }

private:
    const SpatialWatershed& m_field;  // The field; owned by the caller.
    // Neighbour list, when materialised, and the cell order.
    std::vector<unsigned> m_neighbours;
    std::vector<unsigned> m_sorted;
    std::vector<float> m_weights;  // Weight of each cell.
};

// Basin-owned allocation. Feasible boxes are never subdivided for a smaller score.
// Every cell is assigned once; feasibility failures
// are reported, never hidden by dropping support or publishing a partial bake.
SpatialVolumePlan fit_spatial_volumes(
    const SpatialWatershed& field,
    const SpatialVolumeFitSettings& settings = {},
    const BakeExecution& execution = {1}
);
// Fits from prepared `data` instead of the field.
SpatialVolumePlan fit_spatial_volumes(
    const SpatialVolumeFitData& data,
    const SpatialVolumeFitSettings& settings,
    const BakeExecution& execution = {1}
);

// Influence-only pass: preserves allocation, frames and representatives. Heights
// are world-space column tops; underwater columns retain their existing support.
void extend_spatial_reflection_coverage(
    const SpatialWatershed& field,
    SpatialVolumePlan& plan,
    std::span<const float> span_tops,
    const BakeExecution& execution = {1}
);
// Extends from prepared `data` instead of the field.
void extend_spatial_reflection_coverage(
    const SpatialVolumeFitData& data,
    SpatialVolumePlan& plan,
    std::span<const float> span_tops,
    const BakeExecution& execution = {1}
);
// Returns the top of each span's reflection column, `outdoor_height` above open sky.
std::vector<float> spatial_reflection_coverage_tops(
    const BakeScene& geometry, const SpatialWatershed& field, float outdoor_height, float ray_bias
);
std::vector<float> spatial_reflection_coverage_tops(
    const Scene& scene,
    const SpatialWatershed& field,
    float outdoor_height,
    float ray_bias,
    const BakeExecution& execution
);
}  // namespace openrac::lighting::bake_detail
