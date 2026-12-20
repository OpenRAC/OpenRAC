// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Static reflection capture after the final diffuse GI assets have been verified.

#pragma once
#include "enhanced/lighting/bake.h"
#include "enhanced/lighting/bake_workers.h"
#include "enhanced/lighting/environment.h"

namespace openrac::lighting {
namespace bake_detail {
struct SpatialPlacement;
}

// Collision floor graph, authored lighting component, sky exposure and gameplay anchors.
struct EnvironmentFloorSample {
    Float3 position{};                      // Floor point in world space.
    unsigned region = 0;                    // Authored lighting region.
    float sky = 0;                          // Fraction of the sky it sees.
    bool anchor = false;                    // True when gameplay proves the player stands here.
    std::vector<unsigned> neighbours;       // Indices of linked floors.
    std::optional<Float2> height_bounds{};  // Existing coverage envelope, in world Z.
    // Component IDs describe floor connectivity, not authored moods. Null is legacy/unknown
    // evidence; an empty list explicitly means no authored label was assigned.
    std::optional<std::vector<unsigned>> lighting_labels{};
    // Authored swimmable collision surface above this location.
    std::optional<float> water_height{};
    bool swimming_surface = false;     // A virtual gameplay surface, not solid support geometry.
    bool underwater = false;           // Reflection captures never merge across the waterline.
    std::optional<unsigned> island{};  // Shared pre-GI watershed ownership; refinements inherit it.
    float island_clearance = 0;        // Distance from the island's centre line to its walls.
    std::optional<float> water_bottom{};  // Collision-confirmed basin depth for swimmer clearance.
    unsigned evidence = 0;  // Debug: 1 gameplay anchor, 2 authored playable area, 3 swimming entry.
    bool gameplay_anchor = false;  // Retained when a manual area overlaps gameplay evidence.
};

// Collision-derived gameplay geometry; swimmable surfaces are not solid walking support.
struct GameplayTriangle {
    // Corners in world space.
    std::array<Float3, 3> vertices{};
    bool swimmable = false;  // True for a water surface.
};

struct PlayableSurfaceSample {
    Float3 position, normal, view;
    unsigned basin;
    bool water = false;
    float view_distance = 0;  // Distance from the viewing position for visibility samples.
    bool cutscene = false;    // Seen from a cutscene camera position.
    bool authored = false;    // Selected as a render surface in a Structure Hint.
};

// Extend reachable land samples over authored swimmable surfaces, with separate submerged receivers.
void append_swimming_surfaces(
    std::span<const GameplayTriangle> triangles,
    std::vector<EnvironmentFloorSample>& floors,
    float spacing = 2,
    const std::function<bool(Float3)>& wet_mask = {},
    float minimum_swim_depth = 1,
    const BakeTraversalSettings& traversal = {}
);

// One lighting space of the placement, for the viewer's diagnostics.
struct EnvironmentSpaceDiagnostic {
    // Floor cells in the space, its authored region, and its sky band.
    unsigned cells = 0;
    unsigned authored_region = 0;
    unsigned sky_band = 0;
    // Bounds and mean light.
    Float3 minimum{};
    Float3 maximum{};
    Float3 light{};
    std::vector<unsigned> neighbours;     // Indices of neighbouring spaces.
    bool underwater = false;              // True below the waterline.
    std::optional<float> water_height{};  // Water surface height, when the space has one.
};

// Two captures merged into one, for the placement report.
struct EnvironmentProbeMerge {
    // The two merged positions and the one that replaced them.
    Float3 a{};
    Float3 b{};
    Float3 replacement{};
    // Shared coverage, and the fraction of receivers lost.
    float overlap = 0;
    float loss_fraction = 0;
    unsigned trials = 0;  // Positions tried for the replacement.
};

// A capture moved during placement.
struct EnvironmentCaptureMove {
    // Old and new positions.
    Float3 from{};
    Float3 to{};
};

// What the environment placement did and why, for the viewer and the bake log.
struct EnvironmentPlacementReport {
    bool layered_regions = false;  // True when regions are stacked in layers.
    // The capture used everywhere, when there is one.
    std::optional<unsigned> global_capture;
    unsigned authored_volumes = 0;  // Volumes authored by hand.

    // One surface point of the coverage audit.
    struct SurfaceSample {
        // Point and its normal.
        Float3 position{};
        Float3 normal{};
        // Area it stands for, and the share covered.
        float area = 0;
        float coverage = 0;
        // Owning region, and how many regions cover it.
        unsigned owner = ~0u;
        unsigned overlaps = 0;
        unsigned capture_overlaps = 0;  // Captures whose boxes hold it.
    };

    // The surface coverage audit.
    struct SurfaceCoverage {
        std::vector<SurfaceSample> samples;  // Every surface sample.
        std::vector<unsigned> parents;       // Parent region of each added region.
        // Area that needs reflections, and how much of it is covered, weakly covered and not
        // covered.
        double relevant_area = 0;
        double covered_area = 0;
        double weak_area = 0;
        double uncovered_area = 0;
        double overlap_area = 0;  // Area covered by more than one region.
        // Covered and overlap area before refinement.
        double initial_covered_area = 0;
        double initial_overlap_area = 0;
        // Weighted overlap count, now and before.
        double weighted_overlaps = 0;
        double initial_weighted_overlaps = 0;
        // Distinct overlap count, now and before.
        double distinct_overlaps = 0;
        double initial_distinct_overlaps = 0;
        unsigned added_regions = 0;   // Regions the refinement added.
        bool budget_limited = false;  // True when the region budget stopped the refinement.
        bool skipped = false;         // Read-only surface audit was deferred.
    } surface_coverage;

    // One floor cell of the watershed, for the viewer.
    struct WatershedSample {
        Float3 position;             // Cell position.
        unsigned basin;              // Its basin.
        float clearance;             // Distance to the nearest wall.
        bool water_surface = false;  // True on a water surface.
    };

    std::vector<WatershedSample> watershed;   // The watershed cells.
    std::vector<float> floor_locality_radii;  // Locality radius of each floor.
    std::vector<bool> floor_roofs;            // True for each floor under a roof.
    // Floors given, floors the player can reach, and floors rejected.
    unsigned input_floors = 0;
    unsigned playable_floors = 0;
    unsigned rejected_floors = 0;
    // Floors without support, lighting spaces, and samples used to validate.
    unsigned unsupported_floors = 0;
    unsigned lighting_spaces = 0;
    unsigned validation_samples = 0;
    unsigned receiver_only_floors =
        0;  // Supported floors with insufficient clearance for a capture.
    // Conflicting owners, and captures before and after pruning.
    unsigned ownership_conflicts = 0;
    unsigned unpruned_probes = 0;
    unsigned pruned_probes = 0;
    unsigned visible_surface_receivers = 0, visible_surface_reflection_misses = 0;
    unsigned visible_surface_gi_misses = 0, visible_surface_gi_sparse = 0;

    // A capture that broke a placement limit.
    struct PlacementConflict {
        // Capture position and its source floor's position.
        Float3 position;
        Float3 origin;
        // Capture, and the floors that own and receive it.
        unsigned capture;
        unsigned source_floor;
        unsigned receiver_floor;
        // Distance found and the limit.
        float distance;
        float limit;
        bool ownership;  // True for an ownership conflict, false for distance.
    };

    std::vector<PlacementConflict> placement_conflicts;  // Every placement conflict.
    unsigned locality_conflicts = 0;                     // Receivers out of their capture's reach.
    // Spaces before merging, and fragments and graph gaps merged.
    unsigned spaces_before_merge = 0;
    unsigned merged_fragments = 0;
    unsigned merged_graph_gaps = 0;
    // Floor components merged and floor edges bridged.
    unsigned merged_floor_components = 0;
    unsigned bridged_floor_edges = 0;
    // Lowest coverage of any receiver, and the share of receivers covered.
    float minimum_coverage = 1;
    float covered_fraction = 1;
    // Capture pairs tried for merging, and positions tried.
    unsigned merge_pair_attempts = 0;
    unsigned merge_position_trials = 0;
    std::vector<EnvironmentProbeMerge> probe_merges;  // Every merge done.
    std::vector<Float3> capture_positions;            // Final capture positions.
    std::vector<EnvironmentProbe>
        capture_bounds;  // Retain failed placement bounds for coverage diagnosis.
    std::vector<unsigned>
        submerged_captures;  // Stable capture IDs for inspecting waterline separation.
    std::vector<EnvironmentCaptureMove> capture_moves;  // Every capture moved.
    unsigned occlusion_separated_pairs = 0;             // Capture pairs split by occlusion.
    // Capture pairs too close together.
    std::vector<std::array<unsigned, 2>> spacing_conflicts;
    std::vector<unsigned> tolerated_receivers;  // Receivers allowed to miss.
    std::vector<Float3> tolerated_misses;       // Positions of the allowed misses.
    std::vector<unsigned> owners;               // Owning space of each capture.
    // Bounds are indexed by influence region; positions/owners by photograph.
    std::vector<unsigned> influence_captures;
    std::vector<unsigned> influence_owners;
    std::vector<EnvironmentProbe> capture_projections;  // One parallax proxy per influence region.
    // Receivers left uncovered, and floors without support.
    std::vector<Float3> uncovered;
    std::vector<Float3> unsupported;
    std::vector<unsigned> uncovered_owners;          // Owning space of each uncovered receiver.
    std::vector<EnvironmentSpaceDiagnostic> spaces;  // Every lighting space.
    std::uint64_t coverage_hash = 0;                 // Hash of the coverage, for comparing runs.
    // Every receiver and the captures that reach it.
    std::vector<EnvironmentCoverageReceiver> receivers;
};

// Slightly above the 2.5-unit player clearance used by walkability inference.
inline constexpr float kEnvironmentCaptureHeight = 3;

// Expand finalized influence only; photographs, frames, proxies and allocation
// are unchanged. Indoor columns reach collision ceilings; open sky gets 3x the
// ten-unit analysis height. Submerged influence stays below the waterline.
void extend_environment_influence_coverage(
    const BakeScene& collision,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    std::span<EnvironmentInfluence> influences
);

// Read-only surface coverage audit. Reports gaps and overlaps without changing
// captures, influence regions, allocation or projection geometry.
EnvironmentPlacementReport::SurfaceCoverage measure_environment_surface_coverage(
    const BakeScene& render,
    const BakeScene& collision,
    std::span<const EnvironmentFloorSample> floors,
    const BakeSettings& settings,
    std::span<const EnvironmentInfluence> influences,
    std::span<const EnvironmentProbe> captures = {},
    const BakeExecution& execution = {}
);

// Coverage-driven captures above reachable gameplay floors, after the final GI field is available.
EnvironmentAsset bake_environment(
    const BakeScene& scene,
    const BakeSettings& settings,
    std::span<const ProbeVolume> gi,
    std::span<const EnvironmentFloorSample> floors,
    const EnvironmentBakeSettings& options = {},
    const BakeExecution& execution = {},
    EnvironmentPlacementReport* placement = nullptr,
    const BakeScene* gameplay_collision = nullptr,
    const bake_detail::SpatialPlacement* spatial = nullptr,
    const struct ProbeBricks* bricks = nullptr,
    const ProbeVolume* captures = nullptr
);
}  // namespace openrac::lighting
