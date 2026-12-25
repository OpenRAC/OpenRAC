// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Static reflection capture after the final diffuse GI assets have been verified.

#pragma once
#include "polaris/enhanced/lighting/bake.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/environment.h"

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
    // Floor cells in the space, and its sky band.
    unsigned cells = 0;
    unsigned sky_band = 0;
    // Bounds and mean light.
    Float3 minimum{};
    Float3 maximum{};
    Float3 light{};
    std::vector<unsigned> neighbours;     // Indices of neighbouring spaces.
    bool underwater = false;              // True below the waterline.
    std::optional<float> water_height{};  // Water surface height, when the space has one.
};

// What the environment placement did and why, for the viewer and the bake log.
struct EnvironmentPlacementReport {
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
        // Area that needs reflections, and how much of it is covered, weakly covered and not
        // covered.
        double relevant_area = 0;
        double covered_area = 0;
        double weak_area = 0;
        double uncovered_area = 0;
        double overlap_area = 0;  // Area covered by more than one region.
        // Regions and captures over each sample, summed by its area.
        double weighted_overlaps = 0;
        double distinct_overlaps = 0;
        bool skipped = false;  // Read-only surface audit was deferred.
    } surface_coverage;

    // One floor cell of the watershed, for the viewer.
    struct WatershedSample {
        Float3 position;  // Cell position.
        unsigned basin;   // Its basin.
        float clearance;  // Distance to the nearest wall.
    };

    std::vector<WatershedSample> watershed;  // The watershed cells.
    // Floors given, floors the player can reach, and floors rejected.
    unsigned input_floors = 0;
    unsigned playable_floors = 0;
    unsigned rejected_floors = 0;
    // Lighting spaces, and samples used to validate.
    unsigned lighting_spaces = 0;
    unsigned validation_samples = 0;
    unsigned visible_surface_receivers = 0, visible_surface_reflection_misses = 0;
    unsigned visible_surface_gi_misses = 0, visible_surface_gi_sparse = 0;

    std::vector<Float3> capture_positions;  // Final capture positions.
    std::vector<EnvironmentProbe>
        capture_bounds;  // Retain failed placement bounds for coverage diagnosis.
    std::vector<unsigned>
        submerged_captures;        // Stable capture IDs for inspecting waterline separation.
    std::vector<unsigned> owners;  // Owning space of each capture.
    // Bounds are indexed by influence region; positions/owners by photograph.
    std::vector<unsigned> influence_captures;
    std::vector<unsigned> influence_owners;
    std::vector<EnvironmentProbe> capture_projections;  // One parallax proxy per influence region.
    std::vector<Float3> uncovered;                      // Receivers left uncovered.
    std::vector<unsigned> uncovered_owners;             // Owning space of each uncovered receiver.
    std::vector<EnvironmentSpaceDiagnostic> spaces;     // Every lighting space.
    std::uint64_t coverage_hash = 0;                    // Hash of the coverage, for comparing runs.
    // Every receiver and the captures that reach it.
    std::vector<EnvironmentCoverageReceiver> receivers;
};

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
