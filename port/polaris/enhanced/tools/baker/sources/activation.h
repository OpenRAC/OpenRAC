// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A level's bake profile: which probes activate where, the playable area, the bake strategy, and
// the loader of probe assets.

#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "polaris/enhanced/lighting/environment.h"
#include "polaris/enhanced/tools/baker/sources/level_scene.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

namespace openrac::lighting {
// Whether exports of `game` (a manifest's "game", "rac1") and `version` ("pal") can be baked and
// their bakes loaded: Ratchet & Clank's PAL v2.00 and NTSC-U discs, Going Commando's three discs
// and Up Your Arsenal's PAL and NTSC-U discs (launcher/core enhanced.rs, supported, keeps the same
// list).
bool bake_identity_supported(std::string_view game, std::string_view version);

// The same for a port id ("rac1-pal", "rac2-ntsc").
bool bake_identity_supported(std::string_view game_version);

// The highest level number of `game` (a manifest's "game"): 18 for Ratchet & Clank, 30 for Going
// Commando, 53 for Up Your Arsenal (its multiplayer maps).
int highest_level(std::string_view game);

// The lighting inputs a bake is made for; the runtime checks a bake against them.
struct ProbeActivation {
    BakeSettings bake;       // Bake settings.
    unsigned light_set = 0;  // Level light set.
    // Uniform fallback sky colour.
    Float3 environment{0.1f, 0.1f, 0.1f};
};

// A box where the level's look is adjusted.
struct ProbeLookRegion {
    // Bounds in world space.
    Float3 minimum{}, maximum{};
    float feather = 0;       // Width of the fade at its edges.
    float diffuse_gain = 1;  // Scale on the diffuse probe light inside.
};

// Authored evidence for supported floor patches without a nearby gameplay object.
struct PlayableArea {
    // Bounds in world space.
    Float3 minimum{}, maximum{};
};

// Most look regions a level may have.
inline constexpr unsigned kProbeLookRegions = 12;

// Selects floor-based gameplay analysis or one complete scene allocation.
enum class BakeStrategy {
    Gameplay,  // Floor-seeded local GI and reflection captures.
    Scene      // One coarse GI volume over complete render-scene bounds.
};

// Per-level transport and placement configuration, shared with runtime activation.
struct LevelBakeProfile {
    BakeStrategy strategy = BakeStrategy::Gameplay;  // Gameplay analysis is the normal level path.
    std::uint32_t dobbo_building_transport_version = 0;
    EnvironmentBakeSettings environment;  // Reflection settings.
    ProbeActivation activation = [] {     // Lighting inputs, with adaptive rays on by default.
        ProbeActivation result;
        result.bake.adaptive_rays = true;
        return result;
    }();
    // True when the profile sets the ray count or adaptive rays.
    bool explicit_ray_policy = false;
    LegacyProbeSampling legacy_sampling;        // Sampling switches of older bakes.
    std::optional<bool> legacy_nearby_lights;   // The `nearby_mesh_lights` switch, when set.
    std::vector<ProbeLookRegion> look_regions;  // Look regions.
    // Sun and fill gains, when set.
    std::optional<std::array<float, 2>> directional_light_gains;
    std::vector<PlayableArea> playable_areas;                  // Areas the player can reach.
    std::vector<BakeAreaEmitter> area_lights;                  // Authored area lights.
    std::vector<SurfaceEmissionRegion> ceiling_light_regions;  // Generated ceiling light gains.
    // Probe spacing of the sparse grid.
    Float3 sparse_spacing{256, 256, 256};
    // Probe spacing of the dense grids.
    Float3 dense_spacing{4, 4, 4};
    unsigned map_resolution = 6;  // Interior texels per probe map side.
};

// Reads the level's `probe-bake.json` from `directory`, then the one in `overrides` on top. Throws
// on a bad profile.
LevelBakeProfile load_level_bake_profile(
    const std::filesystem::path& directory, const std::filesystem::path& overrides = {}
);

// One level-load session shares scene validation across sparse and dense assets.
// Construct a new session when the scene or lighting inputs change.
class ProbeAssetLoader {
public:
    // Prepares checks of bakes for `level` made with `expected` inputs.
    ProbeAssetLoader(const scene::LevelData& level, const ProbeActivation& expected);
    // Reads and checks the bake at `path`, expanding the maps when asked. Throws when it does not
    // match.
    [[nodiscard]] ProbeVolume load(
        const std::filesystem::path& path, bool expand_linear_maps = false
    ) const;
    // Checks GPU captures stored inside an asset that the caller already opened.
    [[nodiscard]] ProbeVolume load(std::vector<std::uint8_t> bytes) const;
    // Accept a bake made before the implicit defaults changed, then require its policy for regions.
    ProbeVolume load_with_previous_defaults(
        const std::filesystem::path& path,
        const LevelBakeProfile& profile,
        bool expand_linear_maps = false
    );

private:
    // Reads the bake at `path`. Throws when it cannot.
    [[nodiscard]] ProbeVolume read(
        const std::filesystem::path& path, bool expand_linear_maps
    ) const;
    // Throws when the game, level or transport scene does not match.
    void validate_scene(const ProbeVolume& volume) const;
    // Throws when the bake's settings do not match.
    void validate_settings(const ProbeVolume& volume) const;

    std::string m_version;  // Game build of the level.
    int m_level;            // Level number.
    BakeSettings m_bake;    // Expected bake settings.
    // Older sampling to accept, when set.
    std::optional<LegacyProbeSampling> m_legacy_sampling;
    std::uint64_t m_scene_hash;  // Expected scene hash.
};

// Retain GPU-ready file planes; offline diagnostics can request linear maps.
// Reject wrong game/level, stale scene and bake settings before texture upload.
// Never invokes Embree.
ProbeVolume load_level_probes(
    const std::filesystem::path& path,
    const scene::LevelData& level,
    const ProbeActivation& expected,
    bool expand_linear_maps = false
);
}  // namespace openrac::lighting
