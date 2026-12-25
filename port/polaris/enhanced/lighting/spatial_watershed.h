// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The watershed of a level's open space: cells, links, basins and the portals between basins, used
// to place lighting volumes.

#pragma once
#include <algorithm>
#include <ranges>

#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/environment_bake.h"
#include "polaris/enhanced/lighting/spatial_link_tiles.h"

namespace openrac::lighting::bake_detail {
struct Scene;

// The limits and steps of the spatial watershed.
struct SpatialWatershedSettings {
    // Cell spacing across and up, in world units.
    float horizontal_step = 2;
    float vertical_step = 1;
    float air_height_scale = 4;  // Air reach above a floor, in player heights.
    // Tallest span and widest clearance measured.
    float maximum_height = 16;
    float maximum_clearance = 16;
    // Relative prominence weighted by the candidate's elongated XY support.
    float relative_prominence = .25f;
    bool refine_visibility = true;  // True to split basins that cannot see each other.
    // Search radius, and the gain a split must reach.
    float visibility_radius = 32;
    float visibility_split_gain = .12f;
    unsigned maximum_cells = 1000000;  // Most cells before the build gives up.
    // Most bytes the link graph may use.
    std::uint64_t graph_memory_budget = 512ull * 1024 * 1024;
    std::optional<Float3> gravity_centre;
};

// One vertical run of open space above a floor.
struct SpatialSpan {
    Float3 floor{};  // Floor point it stands on.
    // Coordinates along up, measured from the gravity centre on spherical worlds.
    float bottom = 0;
    float top = 0;
    std::optional<float> ceiling;  // Collision ceiling above it, when found.
    // Below the waterline; stopped by the height limit.
    bool underwater = false;
    bool capped = false;
    // Source floors, and the cells it holds.
    std::vector<unsigned> sources;
    std::vector<unsigned> cells;
    Float3 up{0, 0, 1};
    float height_offset = 0;

    [[nodiscard]] float height(Float3 p) const {
        return p[0] * up[0] + p[1] * up[1] + p[2] * up[2] - height_offset;
    }

    [[nodiscard]] Float3 point(float h) const {
        const float delta = h - height(floor);

        return {floor[0] + up[0] * delta, floor[1] + up[1] * delta, floor[2] + up[2] * delta};
    }
};

// One cell of the spatial field.
struct SpatialCell {
    Float3 position{};            // Centre in world space.
    float lateral_clearance = 0;  // Distance to the nearest wall.
    // Its span, basin and connected component.
    unsigned span = 0;
    unsigned basin = ~0u;
    unsigned component = ~0u;
};

// A link between two cells.
struct SpatialLink {
    // The two cells.
    unsigned a;
    unsigned b;
    float aperture;  // Narrowest opening along the link.

    // Returns the cell at the other end from `cell`.
    [[nodiscard]] unsigned other(unsigned cell) const { return cell == a ? b : a; }
};

// A basin of the watershed: one open space.
struct SpatialBasin {
    // Centre and bounds.
    Float3 centre{};
    Float3 minimum{};
    Float3 maximum{};
    float peak_clearance = 0;            // Widest clearance inside it.
    unsigned seed_cell = 0;              // Cell with the widest clearance.
    unsigned watershed_parent = 0;       // Basin it merged into, itself when none.
    float watershed_peak_clearance = 0;  // Peak clearance of that basin.
    // Shape support and prominence describe the original watershed candidate.
    float support_length = 0;
    float support_width = 0;
    // Shape-weighted prominence, and the score that ranks it.
    float relative_prominence = 0;
    float salience = 0;
    // Cell count and component.
    unsigned cells = 0;
    unsigned component = 0;
    bool underwater = false;  // True below the waterline.
};

// An opening between two basins.
struct SpatialPortal {
    // The two basins, and the links that cross.
    unsigned a = 0;
    unsigned b = 0;
    unsigned connections = 0;
    Float3 centre{};             // Centre of the opening.
    float saddle_clearance = 0;  // Clearance at the narrowest point.
    // Connected patch of collision-checked crossings, ordered from basin a to b.
    std::vector<std::pair<unsigned, unsigned>> crossings;
};

// A cell and the cells it can see, for the viewer.
struct SpatialVisibilitySample {
    // The cell and its basin.
    unsigned cell = 0;
    unsigned basin = 0;
    std::vector<unsigned> visible;  // Cells it can see.
};

// A basin split because its parts cannot see each other.
struct SpatialVisibilitySplit {
    // Basin split, and the two new ones.
    unsigned parent = 0;
    unsigned a = 0;
    unsigned b = 0;
    // Visibility score before and after.
    float before = 0;
    float after = 0;
    std::vector<Float3> landmarks;                 // Landmark points tested.
    std::vector<Float3> landmark_normals;          // Their normals.
    std::vector<SpatialVisibilitySample> samples;  // Samples behind the decision.
};

// The visibility test of one basin.
struct SpatialVisibilityAssessment {
    unsigned basin = 0;  // The basin tested.
    // Score before, proposed, and after; -1 when not split.
    float before = 0;
    float proposed = 0;
    float after = -1;
};

// The spatial field: spans, cells, links, basins and portals.
struct SpatialWatershed {
    std::vector<SpatialSpan> spans;                         // Every span.
    std::vector<SpatialCell> cells;                         // Every cell.
    std::vector<SpatialBasin> basins;                       // Every basin.
    std::vector<SpatialPortal> portals;                     // Every portal.
    std::vector<SpatialVisibilitySplit> visibility_splits;  // Every visibility split.
    // Every visibility test.
    std::vector<SpatialVisibilityAssessment> visibility_assessments;
    // Peaks before merging, connected components, and spans rejected.
    unsigned raw_peaks = 0;
    unsigned components = 0;
    unsigned rejected_spans = 0;
    // One record per undirected link. The flat incidence index preserves the
    // order in which links were added at each endpoint.
    std::vector<SpatialLink> links;
    // First incident link of each cell, and the incident link list.
    std::vector<unsigned> offsets;
    std::vector<unsigned> incident;

    // Returns the number of links.
    [[nodiscard]] std::size_t link_count() const {
        return m_tiled_links ? m_tiled_links->size() : links.size();
    }

    // Returns true when the links live in tiles.
    [[nodiscard]] bool uses_tiled_links() const { return bool(m_tiled_links); }

    // Returns link `id`.
    [[nodiscard]] SpatialLink link(unsigned id) const {
        return m_tiled_links ? m_tiled_links->link(id) : links[id];
    }

    // Adds `edge`, moving to tiles when the memory budget in `options` would be passed.
    void append_link(SpatialLink edge, const SpatialWatershedSettings& options);
    // Reserves room for `count` links, picking tiles when they would not fit in memory.
    void prepare_link_storage(const SpatialWatershedSettings& options, std::size_t count);
    // Builds `offsets` and `incident` from the links.
    void index_links();

    // Returns the links that touch `cell`.
    [[nodiscard]] std::span<const unsigned> incident_links(unsigned cell) const {
        return std::span(incident).subspan(offsets[cell], offsets[cell + 1] - offsets[cell]);
    }

    // Returns the cells linked to `cell`.
    [[nodiscard]] auto neighbours(unsigned cell) const {
        return incident_links(cell) | std::views::transform([this, cell](unsigned link) {
                   return this->link(link).other(cell);
               });
    }

    // Returns the narrowest clearance along link `e`.
    [[nodiscard]] float clearance(SpatialLink e) const {
        return std::min({cells[e.a].lateral_clearance, cells[e.b].lateral_clearance, e.aperture});
    }

    // Returns the narrowest clearance along link `id`.
    [[nodiscard]] float clearance(unsigned id) const { return clearance(link(id)); }

private:
    // Tiled link storage; null when links are in `links`.
    std::unique_ptr<TiledSpatialLinks> m_tiled_links;
};

// Shared production spatial graph, independent of saved floor/lighting labels.
// Sparse floor/water evidence bounds the footprint. Air stays in the receiver
// envelope (four times player height); underwater spans extend towards the trusted
// waterline. Ceilings and every graph connection are checked against collision,
// never inferred as solid caps.
SpatialWatershed build_spatial_watershed(
    const Scene& scene,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings = {},
    const SpatialWatershedSettings& options = {},
    const BakeExecution& execution = {1}
);
// Builds the field from plain bake geometry instead of a prepared scene.
SpatialWatershed build_spatial_watershed(
    const BakeScene& geometry,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings = {},
    const SpatialWatershedSettings& options = {},
    const BakeExecution& execution = {1}
);
// Shape-aware persistence filtering over the measured lateral-clearance graph.
// Headroom lives in the span topology, rather than dominating the scalar field.
void segment_spatial_watershed(
    SpatialWatershed& field, const SpatialWatershedSettings& options = {}
);
// Recompute centres, bounds and connected portal patches after label refinement.
void rebuild_spatial_basins(SpatialWatershed& field);
// Splits basins whose parts cannot see each other.
void refine_spatial_visibility(
    const Scene& scene,
    SpatialWatershed& field,
    const BakeSettings& settings = {},
    const SpatialWatershedSettings& options = {}
);
}  // namespace openrac::lighting::bake_detail
