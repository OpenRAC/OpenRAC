// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The lighting baker's interface: the scene it bakes (triangles, textures, materials), its
// settings, and the calls that bake probes and environment captures.

#pragma once
#include <functional>
#include <memory>
#include <optional>

#include "enhanced/lighting/probes.h"

namespace openrac::lighting {
// Offline worker budget borrowed by prepared bakers.
class BakeThreadPool;

namespace bake_detail {
class EmissionAverageCache;
struct Scene;
}  // namespace bake_detail

// Regular subtexel integration footprint; part of the bake settings identity.
inline constexpr unsigned kProbeTexelSamplesPerAxis = 2;

// One triangle of the bake scene and its material.
struct BakeTriangle {
    // Deliberately no source shading normals: transport derives a geometric
    // normal from positions and faces it toward the incoming ray.
    std::array<Float3, 3> vertices;
    Float3 diffuse{0.5f, 0.5f, 0.5f};  // linear, unlit material colour
    // Texture coordinates per corner.
    std::array<Float2, 3> uv{};
    int texture = -1;           // Index into `BakeScene::textures`; -1 for none.
    float alpha_cutoff = 0.5f;  // Alpha below this is a hole.
    // Authored unlit moby multipliers, not terrain/tie prelighting.
    std::array<std::array<float, 4>, 3> multipliers{{{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}};
    Float3 emission{};          // linear radiance; independent of diffuse reflectance
    Float3 visible_emission{};  // Runtime surface radiance, before bake-only emitter boosts.
    // Explicit bake intensities bypass automatic interior emitter boosts.
    bool fixed_emission = false;
    int emission_texture = -1;  // sRGB emission texture, alpha comes from the diffuse material
    bool emission_vertex_colour = false;  // True to tint emission by `emission_colours`.
    // True to average textured emission once for the bake.
    bool average_emission_for_bake = true;
    bool mesh_emission = false;        // True for constant emission over the mesh.
    bool emission_uses_cutout = true;  // True when cut-out texels do not emit.
    float emission_contrast = 1;       // Above 1, spreads emission around mid-grey.
    // Emission tint per corner.
    std::array<Float3, 3> emission_colours{{{1, 1, 1}, {1, 1, 1}, {1, 1, 1}}};
    // True when the corner colours are terrain prelighting.
    bool terrain_prelighting = false;
    // Authored tint per corner.
    std::array<Float3, 3> authored_colours{{{1, 1, 1}, {1, 1, 1}, {1, 1, 1}}};
    float diffuse_scale = 1;  // Scale on the diffuse colour.
};

// A decoded RGBA texture of the bake scene.
struct BakeTexture {
    // Size in texels.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;  // sRGB colour, linear alpha, top row first
};

// Colour controls shared by ordinary material and emission-texture sampling.
// Default fraction of the original terrain vertex lighting used to tint enhanced diffuse.
inline constexpr float kTerrainVertexAlbedoStrength = .5f;

// Options for `bake_material`.
struct BakeMaterialOptions {
    Float3 texture_tint{1, 1, 1};       // GS/sRGB modulation before decoding.
    bool terrain_vertex_albedo = true;  // Decode authored terrain after filtering and tinting.
    float terrain_vertex_albedo_strength =
        kTerrainVertexAlbedoStrength;  // Blend from neutral to the authored multiplier.
};

// Barycentric texture sampling: linear RGB and alpha. Repeat wrapping, as
// exported level materials use. Optional terrain_vertex_albedo filters encoded texels, applies
// the authored vertex/material tint, then decodes once, matching the runtime.
std::array<float, 4> bake_material(
    const struct BakeScene& scene,
    const BakeTriangle& triangle,
    float u,
    float v,
    const BakeMaterialOptions& options = {}
);
// Returns the emitted radiance of `triangle` at barycentric `u`, `v`.
Float3 bake_emission(const struct BakeScene& scene, const BakeTriangle& triangle, float u, float v);

// A directional light of the bake scene.
struct BakeSun {
    Float3 direction{0, 0, -1};  // direction light travels
    // Irradiance it gives a facing surface.
    Float3 irradiance{1, 1, 1};
    bool primary = true;  // True for the level's main sun, which `sunlight_scale` corrects.
};

// A point light of the bake scene.
struct BakePointEmitter {
    Float3 position{};   // Position in world space.
    Float3 intensity{};  // linear radiant intensity; irradiance falls as 1 / distance squared
};

// A one-sided rectangular source without geometry, sampled only by next-event estimation.
struct BakeAreaEmitter {
    Float3 position{};  // Rectangle centre in world units.
    Float3 axis_u{};    // First half-edge; cross(axis_u, axis_v) faces the emitting hemisphere.
    Float3 axis_v{};    // Second half-edge, perpendicular to the first.
    Float3 radiance{};  // Linear emitted radiance, independent of receiver reflectance.
};

// The geometry, materials and lights a bake traces against.
struct BakeScene {
    std::vector<BakeTriangle> triangles;           // Every triangle.
    std::vector<BakeSun> suns;                     // Every directional light.
    std::vector<BakePointEmitter> point_emitters;  // emission only; no occlusion geometry
    std::vector<BakeAreaEmitter> area_emitters;    // Bake-only rectangular sources; never blockers.
    Float3 primary_directional_colour{};           // authored linear RGB, before irradiance * pi
    std::vector<BakeTexture> textures;             // Every texture.
    Float3 environment{0.1f, 0.1f, 0.1f};          // uniform fallback when no sky is selected
    // Linear radiance, top row +Z, longitude zero +Y increasing toward +X.
    std::uint32_t sky_width = 0;
    std::uint32_t sky_height = 0;
    std::vector<Float3> sky_radiance;  // Sky panorama, `sky_width` by `sky_height`.
};

// Spatial override for geometric surface emission, selected by full source-triangle containment.
struct SurfaceEmissionRegion {
    Float3 minimum{};  // Inclusive world-space lower bound.
    Float3 maximum{};  // Inclusive world-space upper bound.
    float scale = 1;   // Absolute bake gain; the last matching region wins.
};

// Conservative planning limits, configurable per level; not a replacement for gameplay physics.
struct BakeTraversalSettings {
    // Longest jump across, highest jump up, and deepest drop, in world units.
    float jump_distance = 12;
    float jump_rise = 4;
    float jump_drop = 8;
    // Player size in world units.
    float player_radius = .5f;
    float player_height = 2.5f;
    float minimum_swim_depth = 1;  // Shallower water uses supported walking floors.
};

// The settings of a probe bake.
struct BakeSettings {
    ProbeTextureFormat texture_format = ProbeTextureFormat::R11G11B10;  // Offline storage policy.
    BakeTraversalSettings traversal{};    // Player limits for floor planning.
    bool use_level_sky = true;            // True to light misses with the level's sky.
    float sky_intensity = 1.0f;           // Scale on the blended sky and ambient tint.
    float surface_emission_scale = 1.0f;  // Bake-only gain for geometric emissive surfaces.
    std::vector<SurfaceEmissionRegion> surface_emission_regions;  // Optional local gain overrides.
    float sky_weight = 0.7f;         // remaining environment colour comes from the primary light
    Float3 sunlight_scale{1, 1, 1};  // fixed per-level linear RGB correction, primary sun only
    // Optional world-space light travel direction; absent preserves authored primary directions.
    std::optional<Float3> sunlight_direction;
    bool terrain_vertex_albedo = true;  // preserve authored terrain shading as an artistic tint
    float terrain_vertex_albedo_strength =
        kTerrainVertexAlbedoStrength;  // Fraction of authored terrain tint to retain.
    // Each probe pairs this many primary directions with independent emitter samples.
    std::uint32_t rays_per_probe = 128;  // 256 adds under 1% median probe difference
    bool adaptive_rays = false;          // CPU convergence checks at 64, 128 and 256; cap at 512
    std::uint32_t bounces = 2;           // a third bounce changes probes by 0.4% median
    std::uint32_t seed = 1;              // Seed of the random directions.
    float ray_bias = 0.002f;             // game world units
    float distance_exponent = 32;        // Exponent of the distance moments.
    float min_inside_fraction = 0.75f;   // paired odd crossings; independent of winding
    std::uint32_t relocation_iterations = 4;  // Relocation passes.
    float relocation_max_fraction = 0.45f;    // radius relative to minimum grid spacing
};

// Bilinear linear-light filtering, wrapping longitude and clamping latitude.
// Sky misses blend sky with primary_directional_colour using sky_weight, then scale by sky_intensity.
// Uniform scene.environment is used if disabled or no panorama is available.
Float3 sample_bake_environment(
    const BakeScene& scene, Float3 direction, const BakeSettings& settings
);

// Prepared, immutable transport state shared by a level's sparse and dense grids.
// The source scene must remain unchanged and outlive the baker; each bake has
// independent output, random seeds and progress. A supplied pool is borrowed for each bake.
class ProbeBaker {
public:
    // Validate the source and build Embree acceleration once; invalid inputs throw. THREADS: the
    // acceleration build's threads (0: every CPU thread); bake() takes its own count.
    // A supplied pool outlives this baker and is used from one calling thread at a time.
    ProbeBaker(
        const BakeScene& scene,
        const BakeSettings& settings,
        std::uint32_t threads = 0,
        BakeThreadPool* pool = nullptr,
        bake_detail::EmissionAverageCache* emission_cache = nullptr
    );
    // Frees the acceleration structure.
    ~ProbeBaker();
    ProbeBaker(const ProbeBaker&) = delete;
    ProbeBaker& operator=(const ProbeBaker&) = delete;

    // Borrow the read-only geometry for placement queries between probe bakes.
    [[nodiscard]] const bake_detail::Scene& geometry() const;

    // Bake one grid with the prepared settings; invalid grids and tracing failures throw.
    ProbeVolume bake(
        const ProbeGrid& grid,
        const std::function<void(std::size_t, std::size_t)>& progress = {},
        std::uint32_t thread_count = 0,
        std::span<const Float3> positions = {}
    ) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  // owns acceleration, not the borrowed source scene
};

// Optional Embree 4 CPU implementation, linked only into offline bake tools.
// Irradiance includes environment and surface bounce light, excluding the
// analytic sun's direct contribution at the receiver. Geometry is two sided
// for transport. Placement uses paired ray-crossing parity, not normals or
// winding. Closed shells are interpreted as solids; open sheets do not define
// an interior. Sealed air rooms require separate occupancy information.
// thread_count is an execution control, excluded from bake identity: 0 uses
// available CPU threads, 1 is serial. Output is identical across thread counts.
// Progress is monotonic, may skip counts, and always runs on the calling thread.
ProbeVolume bake_probes(
    const ProbeGrid& grid,
    const BakeScene& scene,
    const BakeSettings& settings,
    const std::function<void(std::size_t, std::size_t)>& progress = {},
    std::uint32_t thread_count = 0
);

}  // namespace openrac::lighting
