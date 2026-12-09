// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GPU-ready reflection faces, GGX levels and their spatial influence boxes.

#pragma once
#include <filesystem>
#include <map>
#include <optional>

#include "enhanced/lighting/probes.h"

namespace openrac::lighting {
// Bounded per-level capture budget; metadata is shared through a GPU texture buffer.
inline constexpr unsigned kEnvironmentProbeLimit = 512;
// Side of the BRDF lookup table in texels.
inline constexpr unsigned kEnvironmentBrdfSize = 64;
// Omit the sharpest capture level while retaining its source resolution for GGX filtering.
inline constexpr unsigned kEnvironmentFirstMip = 1;

// One capture that lights the whole level.
struct GlobalEnvironmentProbe {
    std::optional<Float3> origin;  // Capture point; the level's centre when unset.
};

// A reflection volume placed by hand.
struct AuthoredEnvironmentVolume {
    // Bounds in world space.
    Float3 minimum{};
    Float3 maximum{};
    std::optional<Float3> origin;  // Capture point; the volume's centre when unset.
    bool level_bounds = false;     // True when the bounds are the whole level.

    // Resolves and validates the origin of a bounded capture.
    [[nodiscard]] Float3 bounded_origin() const;
};

// Per-level capture safety limit, not a placement target.
struct EnvironmentBakeSettings {
    bool enabled = false;               // True to bake reflections.
    bool require_full_coverage = true;  // True to fail when a receiver is left uncovered.
    // Face size, most captures, and GGX filter samples.
    unsigned resolution = 64;
    unsigned maximum_probes = kEnvironmentProbeLimit;
    unsigned filter_samples = 64;
    // Capture spacing, box reach, and the normal and view offsets.
    float spacing = 24;
    float box_distance = 64;
    float normal_bias = .5f;
    float view_bias = .5f;
    float minimum_capture_spacing = 6;  // Closest two captures may be.
    float minimum_space_area = 4;  // World units squared required for an independent open patch.
    bool merge_enabled = true;     // True to merge captures that cover the same area.
    // Overlap needed to merge, and the share of receivers a merge may lose.
    float merge_overlap = .85f;
    float merge_loss_fraction = .005f;
    unsigned merge_max_misses = 2;  // Receivers a merge may leave uncovered.
    // Largest brightness ratio and colour distance between captures that merge.
    float merge_brightness_ratio = 2;
    float merge_colour_distance = .06f;
    // One capture for the whole level, when set.
    std::optional<GlobalEnvironmentProbe> global_probe;
    std::vector<AuthoredEnvironmentVolume> authored_volumes;  // Volumes placed by hand.

    // Returns true when the placement is authored.
    [[nodiscard]] bool has_authored_placement() const {
        return global_probe || !authored_volumes.empty();
    }

    // Returns true when captures are placed over the floors.
    [[nodiscard]] bool uses_floor_placement() const { return enabled && !has_authored_placement(); }
};

// The capture point and the geometry proxy used for box-projected reflections.
struct EnvironmentProbe {
    Float3 position{};  // Capture point.
    ProbeFrame frame;   // Orientation of the boxes.
    // Legacy fallback influence only; explicit regions are stored on EnvironmentAsset.
    Float3 minimum{};
    Float3 maximum{};  // See `minimum`.
    // Box the reflections are projected onto.
    Float3 projection_minimum{};
    Float3 projection_maximum{};

    // Makes a capture at `point` whose influence and projection boxes are `lo` to `hi`.
    // NOLINTNEXTLINE(google-explicit-constructor): the baker passes captures as braced lists
    EnvironmentProbe(Float3 point = {}, Float3 lo = {}, Float3 hi = {})
        : position(point),
          minimum(lo),
          maximum(hi),
          projection_minimum(lo),
          projection_maximum(hi) {}
};

// A projection box for parallax-corrected reflections.
struct EnvironmentProjection {
    ProbeFrame frame;  // Orientation of the box.
    // Bounds in the frame.
    Float3 minimum{};
    Float3 maximum{};
};

// A cheap coverage patch referencing a photograph. Influence and parallax are
// local to the patch; neither has to contain the photograph's camera.
struct EnvironmentInfluence {
    unsigned capture = 0;  // Index of the capture it shows.
    ProbeFrame frame;      // Orientation of the boxes.
    // Influence bounds in the frame.
    Float3 minimum{};
    Float3 maximum{};
    // Older assets and callers can inherit the capture's original proxy.
    std::optional<EnvironmentProjection> projection = std::nullopt;
};

// Number of vec4s per influence region in the metadata.
inline constexpr unsigned kEnvironmentMetadataStride = 6;

// Optional bake diagnostics: accepted visible contributors at floor, body and head height.
struct EnvironmentCoverageReceiver {
    Float3 position{};             // Receiver point.
    unsigned height = 0;           // 0 floor, 1 body, 2 head height.
    std::vector<unsigned> probes;  // Captures that reach it.
    bool water_surface = false;    // True on a water surface.
};

// Six vec4s per influence region: independent influence/projection frames and capture ID.
std::vector<std::array<float, 4>> environment_metadata(
    std::span<const EnvironmentProbe> probes, std::span<const EnvironmentInfluence> influences = {}
);

// Identifies capture ordering and both kinds of bounds without hashing the large radiance atlas.
std::uint64_t environment_capture_hash(
    std::span<const EnvironmentProbe> probes,
    std::uint64_t gi_hash = 0,
    std::span<const EnvironmentInfluence> influences = {}
);

// Each HDR face/level has a gutter and compression-block padding; the BRDF lookup stays separate.
struct EnvironmentAsset {
    // Source capture face size; stored faces start one mip below this resolution.
    unsigned resolution = 128;
    unsigned level = 0;  // Level number.
    // Hashes of the scene, the settings and the GI the captures were made with.
    std::uint64_t scene_hash = 0;
    std::uint64_t settings_hash = 0;
    std::uint64_t gi_hash = 0;
    std::vector<EnvironmentProbe> probes;  // Every capture.
    // Empty only for legacy/in-memory callers: one implicit patch per capture.
    // Atlas dimensions and filtering depend only on probes (photographs).
    std::vector<EnvironmentInfluence> influences;
    std::vector<std::uint32_t> pixels;    // Radiance atlas, when not compressed.
    ProbeTextureFormat colour_format =    // Radiance encoding on disk and GPU.
        ProbeTextureFormat::R11G11B10;    // Radiance encoding on disk/GPU.
    std::vector<std::uint8_t> gpu_bytes;  // Complete directly uploadable radiance plane.
    std::vector<std::uint32_t>
        brdf;  // Uncompressed material-response lookup, independent of radiance.
    // Returns the number of GGX levels stored.
    [[nodiscard]] unsigned levels() const;
    // Returns the stored face size at `mip`, starting with the first retained GGX level.
    [[nodiscard]] unsigned face_resolution(unsigned mip = 0) const;
    // Block-aligned face pitch keeps independent faces and GGX levels out of shared compression blocks.
    [[nodiscard]] unsigned face_pitch(unsigned mip = 0) const;
    // Returns the atlas rows of one capture's faces at every level.
    [[nodiscard]] unsigned stack_height() const;
    // Returns the captures per atlas row.
    [[nodiscard]] unsigned columns() const;
    // Returns the atlas X of `probe`.
    [[nodiscard]] unsigned probe_x(unsigned probe) const;
    // Returns the atlas Y of `probe`.
    [[nodiscard]] unsigned probe_y(unsigned probe) const;
    // Returns the first atlas row of the BRDF table.
    [[nodiscard]] unsigned brdf_row() const;
    // Returns the atlas width in texels.
    [[nodiscard]] unsigned width() const;
    // Returns the atlas height in texels.
    [[nodiscard]] unsigned height() const;
    // Returns the row of `mip` within a capture's stack.
    [[nodiscard]] unsigned level_row(unsigned mip) const;
    // Throws when the asset does not hold together.
    void validate() const;
};

// Matching CPU/GLSL face conventions; UV can extend into gutters.
Float3 environment_direction(unsigned face, Float2 uv);
// Returns the cube face `direction` points at, and the UV on it.
std::pair<unsigned, Float2> environment_face(Float3 direction);
// Returns the reflection `direction` from `point`, corrected for the capture's box.
Float3 environment_box_direction(const EnvironmentProbe& probe, Float3 point, Float3 direction);
// Smooth world-space influence fade, shared by placement validation and the runtime shader.
float environment_probe_coverage(const EnvironmentProbe& probe, Float3 point);
// Finite positive HDR encoding for direct GPU upload.
std::uint32_t pack_environment_colour(Float3 colour);
// Unpacks a colour made by `pack_environment_colour`.
Float3 unpack_environment_colour(std::uint32_t colour);
// Includes every GI payload so replacing a bake invalidates its reflection captures.
using EnvironmentGiPayloads = std::map<std::filesystem::path, std::span<const std::uint8_t>>;
// Hashes the GI payloads in `directory`, using `loaded` bytes where given.
std::uint64_t environment_gi_hash(
    const std::filesystem::path& directory, const EnvironmentGiPayloads& loaded = {}
);
// Portable versioned files; malformed or stale data is never uploaded.
std::vector<std::uint8_t> encode_environment(const EnvironmentAsset& asset);
// Decodes an environment file. Throws on malformed or stale data.
EnvironmentAsset decode_environment(std::span<const std::uint8_t> bytes);
// Retains compressed blocks for runtime upload, expanding only the small capture metadata.
EnvironmentAsset decode_gpu_environment(std::span<const std::uint8_t> bytes);
}  // namespace openrac::lighting
