// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Light probes: the grid frame, one probe's stored light, the probe volume asset, and the CPU
// sampler that the GPU shaders match.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "enhanced/lighting/probe_texture.h"

namespace openrac::lighting {

// A 2D vector.
using Float2 = std::array<float, 2>;
// A 3D vector.
using Float3 = std::array<float, 3>;

// Version six raw-depth assets remain readable; new files carry independent depth and colour tags.
inline constexpr std::uint32_t kProbeFormatVersion = 10;
// The bake version; a grid baked with another version is stale.
inline constexpr std::uint32_t kProbeBakeVersion = 5;
// Probe tiles per row of the GPU atlas.
inline constexpr unsigned kProbeAtlasTilesX = 64;

// Local roll, then pitch and world yaw; shared by GI and reflection boxes.
struct ProbeFrame {
    Float2 axis{1, 0};   // Cosine/sine of local X heading in world XY.
    Float2 pitch{1, 0};  // Cosine/sine of local X elevation.
    Float2 roll{1, 0};   // Cosine/sine of rotation around local X.
    // Returns `world` turned into the frame.
    [[nodiscard]] Float3 to_local(Float3 world) const;
    // Returns `local` turned back into world space.
    [[nodiscard]] Float3 to_world(Float3 local) const;
    // Returns true when the frame's cosines and sines are finite and unit length.
    [[nodiscard]] bool valid() const;
    [[nodiscard]] std::array<float, 4> quaternion() const;  // XYZ vector, W scalar; GPU layout.
};

// Deterministic minimum-volume box search, retaining world alignment when equally good.
ProbeFrame fit_probe_frame(std::span<const Float3> points);

// Baking and CPU reference sampling use linear E; files store fifth-root E.
inline constexpr float kProbeIrradianceGamma = 5.0f;
// Returns the stored fifth root of `linear` irradiance.
float encode_probe_irradiance(float linear);

// Z up, right handed, in game world units. Maps store irradiance (not E/pi)
// and first-hit distance moments in world units and squared world units.
struct ProbeGrid {
    std::uint32_t bake_version = kProbeBakeVersion;  // Bake version the grid was made with.
    Float3 origin{};                                 // First probe in world space.
    ProbeFrame frame;                                // Orientation of the grid.
    // Distance between probes per axis.
    Float3 spacing{16, 16, 16};
    // Probes per axis.
    std::array<std::uint32_t, 3> dimensions{2, 2, 2};
    std::uint32_t map_resolution = 6;       // interior; one gutter texel on every side
    float max_distance = 1024;              // Longest distance a probe records.
    std::string game_version = "rac1-pal";  // Game build the bake is for.
    std::uint32_t level = 0;                // Level number.
    std::uint64_t scene_hash = 0;           // Hash of the baked scene.
    std::uint64_t settings_hash = 0;        // Hash of the bake settings.

    // Returns the number of probes.
    [[nodiscard]] std::size_t probe_count() const;
    // Returns the texels of one probe's map, gutters included.
    [[nodiscard]] std::size_t texels_per_probe() const;
    // Throws when the grid does not hold together.
    void validate() const;
};

// One probe of the grid.
struct Probe {
    Float3 offset{};         // relocation from nominal grid position
    bool valid = false;      // True when the probe found open space.
    bool relocated = false;  // Individual relocation changed the shared aligned starting position.
};

// Stored depth layout; legacy assets retain their exact RG32F moments.
enum class ProbeDepthFormat : std::uint32_t {
    Moments = 0,
    Astc4x4 = 1,
    Rg8 = 2,  // Legacy normalized mean/spread bytes with per-probe FP32 decoding ranges.
    Rg16 = 3  // Curved 16-bit UNORM mean/spread channels with per-probe FP32 decoding ranges.
};

// A probe grid and its baked maps.
struct ProbeVolume {
    ProbeGrid grid;             // The grid.
    std::vector<Probe> probes;  // Every probe.
    // Probe index x + nx*(y + ny*z), then row-major padded octahedral maps.
    std::vector<Float3> irradiance;
    std::vector<Float2> distance_moments;  // First-hit distance and its square per texel.
    // Runtime owns the file buffer, with GPU-ready row-major texture planes.
    // Linear maps are only expanded by offline tools/reference tests.
    std::vector<std::uint8_t> gpu_bytes;
    std::size_t gpu_offset = 0;         // Offset of the planes in `gpu_bytes`.
    ProbeTextureFormat colour_format =  // Stored colour plane format.
        ProbeTextureFormat::R11G11B10;  // Stored colour plane format.
    // Encoded depth retains local mean/spread with FP32 per-probe decoding ranges.
    ProbeDepthFormat depth_format = ProbeDepthFormat::Moments;
    // encode_probe_irradiance of every irradiance texel, kept by offline decoding so CPU sampling
    // need not recompute it per read; empty otherwise. Never stored.
    std::vector<Float3> encoded_irradiance;
    // Returns the bounded byte sizes of colour, depth, relocation, spread and ranges.
    [[nodiscard]] std::array<std::size_t, 5> plane_sizes() const;
    // Returns the atlas rows the probes need.
    [[nodiscard]] std::size_t atlas_rows() const;
    // Returns the probes the atlas rows can hold.
    [[nodiscard]] std::size_t atlas_capacity() const;
    // Returns stored plane `plane` of `gpu_bytes`.
    [[nodiscard]] std::span<const std::uint8_t> gpu_plane(unsigned plane) const;

    // Returns a volume for `grid` with every map allocated.
    static ProbeVolume allocate(const ProbeGrid& grid);
    // Returns the world position of `probe`, its offset included.
    [[nodiscard]] Float3 position(std::size_t probe) const;
    // Throws when the volume does not hold together.
    void validate() const;
};

// Returns the octahedral UV of `direction`.
Float2 oct_encode(Float3 direction);
// Returns the direction of octahedral `uv`.
Float3 oct_decode(Float2 uv);
// Populate gutters after filtering the interiors. Shared layout for CPU/GPU.
void update_probe_gutters(ProbeVolume& volume);

// One probe lookup.
struct ProbeSample {
    Float3 irradiance{};  // Irradiance at the point.
    float weight = 0;     // Sum of the probe weights.
    // Fraction of normal-weighted support surviving validity and occlusion.
    float confidence = 0;
    // Available normal-weighted support before visibility rejection.
    float coverage = 0;
    // Local CPU sampler diagnostic: moment visibility after validity/receiver-plane weighting, before the
    // low-support fade. Unlike confidence, this does not treat empty-space wrap as occlusion.
    float visibility = 0;
};

// Empty means use original lighting. Biases are world-space offsets; view_offset
// is normally the normalized direction toward the camera times its bias. This is
// the CPU reference for fragment sampling. Cell selection, interpolation and
// moments use the biased position; membership and the plane guard use position.
std::optional<ProbeSample> sample_probes(
    const ProbeVolume& volume,
    Float3 position,
    Float3 normal,
    float normal_bias = 0.02f,
    Float3 view_offset = {}
);
// Samples like `sample_probes`, without treating empty space across walls as dark.
std::optional<ProbeSample> sample_local_probes(
    const ProbeVolume& volume,
    Float3 position,
    Float3 normal,
    float normal_bias = 0.02f,
    Float3 view_offset = {}
);

// Pair validation and fixed-local sampling. Camera-selected regions
// use probe_regions.h. Validate once at activation; blend irradiance, not moments.
// Missing dense probes fade to coarse. Valid but occluded dense support stays
// dark, with a smooth low-visibility fade rather than bright coarse fallback.
void validate_probe_pair(const ProbeVolume& coarse, const ProbeVolume& dense);
// Returns 1 inside the grid, easing to 0 at its faces.
float probe_boundary_weight(const ProbeGrid& grid, Float3 position);
// Call for points inside the grid. Measures normal-weighted valid support before occlusion.
float probe_grid_support(
    const ProbeVolume& volume, Float3 position, Float3 normal, float normal_bias, Float3 view_offset
);

// Returns the smoothstep of `support`.
inline float probe_support_weight(float support) {
    return support * support * (3 - 2 * support);
}

// Samples the `dense` volume where it has support, and `coarse` elsewhere.
std::optional<ProbeSample> sample_probe_volumes(
    const ProbeVolume& coarse,
    const ProbeVolume* dense,
    Float3 position,
    Float3 normal,
    float normal_bias = 0.02f,
    Float3 view_offset = {}
);

// Portable little-endian format; no C++ struct dumps or platform-size fields.
std::vector<std::uint8_t> encode_probes(const ProbeVolume& volume);
// Decodes a probe file and expands its maps. Throws on malformed data.
ProbeVolume decode_probes(std::span<const std::uint8_t> bytes);
// Move the read buffer into the runtime resource without unpacking map texels.
ProbeVolume decode_gpu_probes(std::vector<std::uint8_t> bytes);
// Returns true when `volume` was baked for this game build, level, scene and settings.
bool probe_identity_matches(
    const ProbeVolume& volume,
    const std::string& game_version,
    std::uint32_t level,
    std::uint64_t scene_hash,
    std::uint64_t settings_hash
);

}  // namespace openrac::lighting
