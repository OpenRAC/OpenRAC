// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The sun's shadow cascades: how the camera's view is split into four cascades, each cascade's
// light-space matrix snapped to its texels, the volume its casters can lie in, and the key the
// static shadow cache (shadow-static-cache) compares. Pure arithmetic: the level renderer draws
// the cascades (level_shadows.cpp, prepare_sun_shadow) and the shadow atlas holds them
// (shadow_atlas.h).

#pragma once
#include <cstdint>
#include <cstring>

#include "renderer/renderer.h"

namespace openrac::scene {
// The shared directional slots, all available to the main light.
inline constexpr unsigned kSunCascades = renderer::kDirectionalCascadeSlots;
// The side in texels of a far cascade's map at full quality.
inline constexpr int kSunResolution = 1024;
// The side in texels of each cascade's map at full quality, nearest first.
inline constexpr std::array<int, kSunCascades> kSunResolutions{2048, 1024, 1024, 1024};
// The weight of the logarithmic split against the even one when placing the cascades' ends.
inline constexpr float kSunSplitLambda = 0.85f;

// The sun's cascades for one frame: each one's matrix, caster volume and receiver slice.
struct SunCascades {
    // The space a cascade's casters can lie in, as up to six planes facing inwards.
    struct CasterVolume {
        // The receiver footprint extruded infinitely along the sun direction.
        // Empty: a degenerate/unusual projection; retain square-map culling.
        std::array<std::array<float, 4>, 6> planes{};
        // How many of `planes` are used; 0 for an empty volume.
        unsigned plane_count = 0;
        float margin = 0;  // How far outside the receiver footprint its casters are needed.
    };

    // Each cascade's snapped world to light clip space matrix.
    std::array<renderer::Mat4, kSunCascades> matrices{};
    // Each cascade's caster volume.
    std::array<CasterVolume, kSunCascades> casters{};
    // The world corners of each cascade's receiver slice, which its caster volume encloses.
    std::array<std::array<renderer::Vec3, 8>, kSunCascades> corners{};
    std::array<float, kSunCascades> ends{};  // Each cascade's far view distance.
    float near_distance = 0.1f;              // The view distance the first cascade starts at.
    renderer::Vec3 travel_direction{};       // The sun's light direction, normalised.
};

// The share of a cascade's radius (cascades 1 to 3) by which its caster volume reaches past
// the margin its receivers need, when the far cascades may be kept for a frame
// (shadow-far-alternate): the next frame's receivers may move that far and still find their
// casters.
inline constexpr float kFarCascadeSlack = 0.0625f;

// Returns `count` cascades covering the camera's view out to `distance`, for light travelling
// along `direction`, with casters between `caster_low` and `caster_high`. `first_resolution` is
// the index in kSunResolutions of the first cascade's size. Throws std::runtime_error on a bad
// configuration or a camera that cannot be inverted.
// Rigid camera view, arbitrary invertible perspective/orthographic projection.
// Caster bounds extend depth independently of the camera frustum. `far_slack` widens the caster
// volumes of cascades 1 to 3 by that share of their radius.
SunCascades sun_cascades(
    const renderer::Camera& camera,
    renderer::Vec3 direction,
    renderer::Vec3 caster_low,
    renderer::Vec3 caster_high,
    float distance = renderer::kSunShadowDistance,
    renderer::ShadowQuality quality = renderer::ShadowQuality::High,
    float far_slack = 0,
    unsigned count = kSunCascades,
    unsigned first_resolution = 0
);

// Returns whether every point of `corners` has the casters it needs in a cascade drawn with
// `matrix` for `volume`: inside the volume by its margin, and that far inside the map's square.
// An empty volume holds nothing.
bool receivers_inside(
    const std::array<renderer::Vec3, 8>& corners,
    const SunCascades::CasterVolume& volume,
    const renderer::Mat4& matrix
);

// Exact near-map reuse requires the same projection and the complete receiver filter footprint
// inside the previous, padded caster volume.
bool near_receivers_inside(
    const std::array<renderer::Vec3, 8>& corners,
    const SunCascades::CasterVolume& volume,
    const renderer::Mat4& drawn_matrix,
    const renderer::Mat4& matrix
);

// What a sun cascade's static casters (terrain, ties, shrubs) in the static shadow cache were
// drawn for (shadow-static-cache, docs/port/RENDER_PERF.md, R-18): the cascade's snapped
// view-projection, its caster volume (the receiver footprint, which follows the camera), whether
// the hero's casters were left to the hero map, and the generation of the scene's static layers.
// Equal keys draw the same static depth, so a hit copies the cached rectangle instead.
struct StaticShadowKey {
    bool valid = false;                            // False until a cascade is drawn.
    std::array<float, 16> matrix{};                // The cascade's view-projection.
    std::array<std::array<float, 4>, 6> planes{};  // Its caster volume's planes.
    unsigned plane_count = 0;                      // How many of them are used.
    bool separate_hero = false;                    // The hero's casters are the hero map's.
    std::uint64_t generation = 0;                  // LevelScene's static layers' generation.
};

// Returns whether `a` and `b` are the same key. The floats are compared by their bits, so that a
// matrix that differs only in -0 against +0, or in a NaN, misses (never a stale hit).
inline bool same_static_key(const StaticShadowKey& a, const StaticShadowKey& b) {
    return a.valid && b.valid && a.plane_count == b.plane_count
           && a.separate_hero == b.separate_hero
           && a.generation == b.generation
           // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): the bits, on purpose (above)
           && std::memcmp(a.matrix.data(), b.matrix.data(), sizeof(a.matrix)) == 0
           // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): the bits, on purpose (above)
           && std::memcmp(a.planes.data(), b.planes.data(), sizeof(a.planes)) == 0;
}
}  // namespace openrac::scene
