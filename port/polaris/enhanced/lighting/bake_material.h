// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Alpha-only material queries shared by traversal and emitter sampling.

#pragma once
#include <span>

#include "polaris/enhanced/lighting/bake.h"

namespace openrac::lighting::bake_detail {
// Shared by sequential stages of one bake. The borrowed scene's textures stay immutable.
class EmissionAverageCache {
public:
    // Prepares the cache for `scene`, which must outlive it.
    explicit EmissionAverageCache(const BakeScene& scene);
    // Frees the cache.
    ~EmissionAverageCache();
    EmissionAverageCache(const EmissionAverageCache&) = delete;
    EmissionAverageCache& operator=(const EmissionAverageCache&) = delete;

private:
    friend struct Scene;
    struct Impl;
    std::unique_ptr<Impl> m_impl;  // The cached averages.
};

// Match diffuse bilinear coverage without evaluating colour or emission.
float material_opacity(const BakeScene& scene, const BakeTriangle& triangle, float u, float v);

// The emitted light of a triangle.
struct EmissionIntegral {
    Float3 average{};     // Mean linear radiance over the emitting part.
    double coverage = 0;  // Fraction of the triangle that emits.
};

// Integrates linear radiance and the fraction of the triangle admitted by its emission mask.
EmissionIntegral integrate_bake_emission(
    const BakeScene& scene, const BakeTriangle& triangle, bool known_opaque = false
);

// One triangle to integrate.
struct EmissionIntegralRequest {
    std::size_t triangle;  // Index into the scene's triangles.
    bool known_opaque;     // True when the triangle is known to be opaque.
};

// Integrates every request, sharing work between triangles with the same material.
std::vector<EmissionIntegral> integrate_mesh_emission(
    const BakeScene& scene, std::span<const EmissionIntegralRequest> requests
);
// Area average of emitted linear RGB over the accepted emitting surface.
std::optional<Float3> average_bake_emission(
    const BakeScene& scene, const BakeTriangle& triangle, bool known_opaque = false
);
}  // namespace openrac::lighting::bake_detail
