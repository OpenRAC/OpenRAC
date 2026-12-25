// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string_view>

#include "polaris/enhanced/lighting/probes.h"

namespace openrac::lighting {

inline constexpr std::string_view kProbeBrickSidecar = "probe-bricks.orpb";
inline constexpr std::string_view kStandaloneProbeBricks = "probe-bricks-standalone.orpb";
inline constexpr std::string_view kRuntimeBakeMarker = "runtime-bake.json";
// Keep lookup uploads below the portable storage-buffer range.
inline constexpr std::size_t kMaxBrickLookupBytes = 80 * 1024 * 1024;
inline constexpr std::size_t kMaxBrickCandidates = 32;
// A complete boundary apron may extend the normal candidate budget.
inline constexpr std::size_t kMaxExpandedBrickCandidates = 48;

struct BrickProbe {
    Float3 position;
    float radius;
    std::uint32_t tile;     // High bit identifies a coarse source.
    bool authored = false;  // Wider support is limited by visibility outside the local radius.

    [[nodiscard]] std::uint32_t atlas_tile() const { return tile & 0x3FFFFFFFu; }
};

struct BrickReceiver {
    Float3 position, normal;
};

struct BrickLightingContribution {
    Float3 irradiance{};  // Weighted square-root irradiance.
    float weight = 0;
    float facing_support = 0;
};

// The CPU equivalent of a single free-probe shader contribution.
BrickLightingContribution sample_brick_contribution(
    const ProbeVolume& captures,
    std::size_t index,
    const BrickProbe& probe,
    Float3 position,
    Float3 normal,
    Float3 receiver,
    float membership = 1.f
);

// Optional offline receiver evidence for prioritizing visible, useful captures in crowded bricks.
struct BrickSelection {
    std::span<const BrickReceiver> receivers;
    std::function<bool(const BrickProbe&, const BrickReceiver&)> visible;
    std::function<bool(const BrickProbe&, Float3, Float3)> occluded = {};
    std::function<BrickLightingContribution(const BrickProbe&, const BrickReceiver&)> lighting = {};
    // Offline callers may distribute independent roots on their shared worker pool.
    std::function<void(std::size_t, const std::function<void(std::size_t)>&)> parallel = {};
};

struct ProbeBrickStats {
    std::array<std::size_t, 4> bricks_by_size{};  // 16, 8, 4, 2 world units.
    std::size_t occupied_cells = 0;
    std::size_t overflow_cells = 0;
    std::size_t capped_cells = 0;
    std::size_t blend_cells = 0;
    std::size_t uncapped_max = 0;
    std::size_t visibility_pruned_candidates = 0;
    std::size_t lighting_pruned_candidates = 0;
    std::size_t candidate_assignments = 0;
    std::vector<std::size_t> candidate_histogram;
};

// A GPU-only lookup hashes 16-unit parents and reads a flat 64-entry quarter-cell table
// for subdivided parents. Candidate lists and capture records retain their baked contents.
struct ProbeBrickGpuLookup {
    std::vector<std::uint32_t> words;
    std::array<std::uint32_t, 2> hash_reciprocals() const;
};

// The 24-word baked header precedes the flat brick hash, list ranges, packed IDs,
// position/radius texels and source tiles.
struct ProbeBricks {
    std::vector<std::uint32_t> words;

    // Reads the placement flag before validating the lookup against its capture assets.
    [[nodiscard]] bool free_placement() const;
    // Rebuild a legacy lookup from its validated capture records. Returns true if upgraded.
    bool upgrade();
    // Number of probe records in a validated lookup.
    [[nodiscard]] std::uint32_t probe_count() const;
    // Repack the verified bake for a single parent hash lookup at runtime.
    [[nodiscard]] ProbeBrickGpuLookup gpu_lookup(
        std::span<const std::array<float, 4>> depth_ranges,
        std::span<const std::uint32_t> destinations = {}
    ) const;
    [[nodiscard]] std::vector<std::uint32_t> candidates(
        Float3 receiver, bool* needs_blend = nullptr, bool* incomplete = nullptr
    ) const;
    [[nodiscard]] std::span<const std::uint32_t> candidate_ids(
        Float3 receiver,
        std::span<std::uint32_t, kMaxExpandedBrickCandidates> storage,
        bool* needs_blend = nullptr,
        bool* incomplete = nullptr
    ) const;
    [[nodiscard]] float spatial_coverage(Float3 receiver) const;
    [[nodiscard]] BrickProbe probe(std::uint32_t id) const;
    // Reorder records and candidate IDs to match atlas tile order, retaining selection.
    void sort_by_tile();
    // Arrange capture tiles into 4x4 atlas groups using shared candidate lists.
    [[nodiscard]] std::vector<std::uint32_t> coherent_atlas_tiles(
        std::size_t first, std::size_t total, unsigned width
    ) const;
    void validate(std::uint64_t fingerprint, std::size_t atlas_capacity) const;
    // Redirect a validated lookup to a smaller atlas. False leaves mixed-source lookups intact.
    bool relocate_atlas_tiles(std::size_t first, std::size_t count, std::size_t destination);
    // Bind a validated, relocated lookup to its retained source assets.
    void rebind_source(std::uint64_t fingerprint);
};

// Free placements store their capture payload alongside the unchanged shader lookup.
struct ProbeBrickAsset {
    ProbeBricks lookup;
    std::vector<std::uint8_t> captures;
};

// CPU reference for reflection captures using the same free-probe lookup and sparse fallback as gameplay.
std::optional<ProbeSample> sample_free_probe_bricks(
    const ProbeBricks& lookup,
    const ProbeVolume& sparse,
    const ProbeVolume& captures,
    Float3 position,
    Float3 normal,
    float normal_bias,
    Float3 view_offset,
    float& local_weight
);

// Dense fraction of a supported receiver without evaluating its irradiance or visibility maps.
std::optional<float> free_probe_support(
    const ProbeBricks& lookup,
    const ProbeVolume& sparse,
    const ProbeVolume& captures,
    Float3 position,
    Float3 normal,
    float normal_bias,
    Float3 view_offset
);

// Read a packed asset or a legacy raw lookup from one open file.
ProbeBrickAsset read_probe_brick_asset(const std::filesystem::path& path);
// Write the lookup and optional capture payload to a single publishable stream.
void write_probe_brick_asset(
    std::ostream& output,
    const ProbeBricks& lookup,
    std::span<const std::uint8_t> captures,
    bool compress = true
);

std::uint64_t brick_source_fingerprint(
    const ProbeVolume& base,
    std::span<const ProbeVolume> regions,
    const ProbeVolume* captures = nullptr
);
// Validate all referenced sources and detach a capture-only lookup from the regional atlas.
// Returns true when the lookup can be used with the sparse fallback and its captures alone.
bool prepare_probe_brick_lookup(
    ProbeBricks& lookup,
    const ProbeVolume& sparse,
    std::span<const ProbeVolume> regions,
    const ProbeVolume* captures
);
std::vector<BrickProbe> import_brick_probes(
    const ProbeVolume& base,
    std::span<const ProbeVolume> regions,
    float radius_multiplier,
    std::size_t& duplicates
);
// Import the legacy capture grids into the production lookup for gameplay.
ProbeBricks import_legacy_brick_lookup(
    const ProbeVolume& base, std::span<const ProbeVolume> regions
);
ProbeBricks build_probe_bricks(
    std::span<const BrickProbe> probes,
    std::uint64_t fingerprint,
    ProbeBrickStats& stats,
    bool free_placement = false,
    const BrickSelection& selection = {}
);
}  // namespace openrac::lighting
