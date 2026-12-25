// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow casters' draw lists: a level mesh's primitives grouped into the index ranges the
// shadow pass draws, and those ranges cut into small chunks with bounds for culling. Built once per
// mesh; what is visible and which cascade draws it is decided each frame elsewhere.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "polaris/features/scene/level.h"

namespace openrac::scene {

// Geometry and material classification only; visibility, instances and cascade state stay live.
struct ShadowDrawRange {
    std::uint32_t first = 0;  // First index of the range in the mesh's index buffer.
    std::uint32_t count = 0;  // Number of indices in the range.
    int material = -1;        // Only alpha-tested ranges require a material.
    bool solid = false;       // True when it may use the depth-only shader with no texture.
};

// True when an opaque primitive from index `first`, `solid` or not, cannot join `run`: the run has
// indices, and the primitive does not follow them or needs the other program.
bool breaks_run(const ShadowDrawRange& run, std::uint32_t first, bool solid);
// Adds an opaque primitive's `count` indices from `first` to `run`, starting it there when it is
// empty.
void extend_run(ShadowDrawRange& run, std::uint32_t first, std::uint32_t count, bool solid);

// Returns the ranges the shadow pass draws for a mesh's `primitives`. Blended, metal and mostly
// transparent materials cast no shadow and are left out; alpha-tested ones keep a range each.
// `solid_primitives` marks the primitives that may use the solid shader when `allow_solid` is
// true.
//
// Joins adjacent opaque ranges without crossing discarded materials or changing alpha coverage.
std::vector<ShadowDrawRange> prepare_shadow_draws(
    std::span<const Primitive> primitives,
    std::span<const Material> materials,
    const std::vector<bool>& solid_primitives,
    bool allow_solid
);

// Small consecutive opaque triangle ranges, with conservative local-space bounds.
// Alpha ranges remain whole, with bounds too. Invalid bounds always survive culling.
struct ShadowGeometryRange {
    ShadowDrawRange draw;          // The indices this chunk draws.
    renderer::Vec3 low{}, high{};  // Corners of the local-space box around its vertices.
    bool bounded = false;          // False when the box is not valid, so it is never culled.
};

// Returns `draws` cut into chunks with bounds: solid ranges into chunks of at most 128 triangles,
// other ranges whole. A range whose count is not whole triangles or that runs past `indices` is
// kept as is, unbounded.
std::vector<ShadowGeometryRange> prepare_shadow_geometry(
    std::span<const ShadowDrawRange> draws,
    std::span<const Vertex> vertices,
    std::span<const std::uint32_t> indices
);

}  // namespace openrac::scene
