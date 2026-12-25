// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Interior inference for the lighting bake: the collision triangles, the level's transitions and
// light sources, and the indoor cells and regions found from them.

#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "polaris/enhanced/lighting/ceiling_light_settings.h"

namespace openrac::lighting::interiors {
// A point in world space.
using Point = std::array<float, 3>;

// One collision triangle.
struct Triangle {
    // Corners in world space.
    std::array<Point, 3> vertices;
    bool support = true;  // water may block rays but is not walkable ground
    // True for the ship's pass-through collision (surface 6).
    bool ship_pass_through = false;
};

// A lighting transition of the level: a unit square portal between two light sets.
struct Transition {
    unsigned id = 0;  // Transition number.
    // World to local, row-vector layout, as stored by RAC1.
    std::array<float, 16> inverse{};
    // Light set on each side.
    std::array<int, 2> light{};
    // Ambient RGB bytes on each side.
    std::array<std::array<unsigned, 3>, 2> ambient{};
};

// A world-space seed for an existing light set and ambient colour.
struct LightingSource {
    Point position;                                 // Enclosed-air position.
    int light = 0;                                  // Level light-set index.
    std::array<unsigned, 3> ambient{};              // Ambient RGB bytes.
    Point up{0, 0, 1};                              // Local deck normal for ceiling lighting.
    unsigned frame = 0;                             // Shared lighting frame ID. Zero is world up.
    std::optional<CeilingLightSettings> ceiling{};  // Explicit tuning for this environment.
};

// The sampling limits of the inference.
struct Settings {
    // Cell spacing, player height and radius, and highest step, in world units.
    float spacing = 2;
    float height = 2.5f;
    float radius = 0.45f;
    float step = 2;
    // Cosine of the steepest walkable slope, and how far a sky ray goes.
    float slope_cosine = 0.65f;
    float sky_distance = 128;
    unsigned max_cells = 2000000;  // Most cells before the inference gives up.
    // Triangulated two-sided polygons used only for lighting connectivity.
    std::vector<Triangle> lighting_barriers;
    std::vector<LightingSource> lighting_sources;  // Authored indoor seeds, in input order.
    // Lights the level gives its placed objects. They label only what nothing above reaches.
    std::vector<LightingSource> placed_sources;
};

// One sampled floor cell.
struct Cell {
    Point position;          // Cell position.
    unsigned component = 0;  // Its walkable component.
    float sky = 0;           // Fraction of the sky it sees.
};

// The cell on one side of a transition.
struct Seed {
    // Transition, and which side.
    unsigned transition = 0;
    unsigned side = 0;
    int cell = -1;       // Cell found; -1 for none.
    unsigned label = 0;  // Label given to it.
    Point target{};      // Point searched from.
};

// A labelled region of cells.
struct Region {
    // Its cells, and the labels that reach it.
    std::vector<unsigned> cells;
    std::vector<unsigned> labels;
    float sky = 0;  // Mean sky fraction.
};

// Authored coverage leaves unreachable cells on the existing transition path.
inline constexpr unsigned kUnreachedSourceCell = ~0u;
// Marks a cell two authored sources disagree on.
inline constexpr unsigned kConflictingSourceCell = ~1u;

// The result of the inference.
struct Result {
    std::vector<Cell> cells;                   // Every cell.
    std::vector<Seed> seeds;                   // Two seeds per transition.
    std::vector<unsigned> source_cell_labels;  // Optional per-cell overrides in floor sample order.
    std::vector<unsigned> source_labels;       // Label per authored source, or ~0u if rejected.
    std::vector<unsigned> placed_cell_labels;  // As source_cell_labels, from the placed sources.
    std::vector<unsigned> placed_labels;       // As source_labels, from the placed sources.
    std::vector<Region> regions;               // Every region.
    // Physical walkability includes edges across authored lighting transitions.
    std::vector<std::array<unsigned, 2>> walkable_edges;
    unsigned blocked_portal_edges = 0;  // Walkable edges cut by a transition or barrier.
    unsigned refined_cells = 0;  // Half-spacing samples added only at disconnected coarse links.
};

// Returns `world` in the transition's local space.
Point local(const Transition& transition, Point world);
// Returns `local` in world space.
Point world(const Transition& transition, Point local);
// Returns true when the segment `a` to `b` passes through the transition's portal.
bool crosses_transition(const Transition& transition, Point a, Point b);
// Collision-only, winding-independent sampled walkability. This is not a
// gameplay navigation mesh, and creates no lighting/bake output.
Result infer(
    const std::vector<Triangle>& triangles,
    const std::vector<Transition>& transitions,
    const Settings& settings = {}
);
}  // namespace openrac::lighting::interiors
