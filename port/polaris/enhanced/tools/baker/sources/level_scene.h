// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Exported probe transport and conversion statistics; allocation and identity have separate headers.

#pragma once
#include <array>
#include <stdexcept>

#include "polaris/enhanced/lighting/bake.h"
#include "polaris/features/scene/level.h"

namespace openrac::lighting {
struct RenderPrimitiveRange;

// A level with nothing for light to bounce off (the flight between planets, level 98: only its
// sky): no bake to make, not a failure. The tool exits with kNothingToBake for it.
struct NothingToBake : std::runtime_error {
    // Takes the message of `std::runtime_error`.
    using std::runtime_error::runtime_error;
};

// Exit code of a level with nothing to bake.
inline constexpr int kNothingToBake = 3;

// Loads the render export and the bake-only scenery selections. Throws on invalid inputs.
scene::LevelData load_bake_scene_level(
    const std::filesystem::path& directory, const std::filesystem::path& overrides = {}
);

// A level's bake scene and what went into it.
struct BakeSceneExport {
    BakeScene scene;  // The bake scene.
    std::optional<Float3> gravity_centre;
    // Bounds of the receivers.
    Float3 bounds_min{}, bounds_max{};
    std::array<std::size_t, 4> instances{};      // terrain, ties, shrubs, selected static mobys
    std::size_t automatic_liquid_triangles = 0;  // Liquid triangles found without authoring.
    std::size_t surface_instances = 0;           // animated surfaces supplied for static transport
    // Packets skipped as blended or reflective, and faces skipped as degenerate.
    std::size_t skipped_blended = 0, skipped_degenerate = 0;
    // Mobys skipped as moving, and glow skipped as not emitting.
    std::size_t skipped_mobys = 0, skipped_glow = 0;
    std::size_t emissive_triangles = 0;  // Triangles that emit light.
    std::uint64_t scene_hash = 0;        // Hash of the scene.
};

// Static exported render meshes plus explicitly selected unskinned mobys.
// Moving mobys, stand-in boxes and sky meshes are excluded from
// occlusion/transport geometry; the exported sky panorama supplies environment.
// Activation passes analyze_liquids=false: it fingerprints the same raw inputs
// without performing bake-only liquid analysis. Existing proxy surfaces still load.
// Format 3 has no terrain light selector, so the initial experiment explicitly
// selects one light set instead of summing every set in the level.
BakeSceneExport export_probe_scene(
    const scene::LevelData& level,
    unsigned light_set,
    Float3 environment,
    bool analyze_liquids = true,
    std::vector<RenderPrimitiveRange>* render_primitives = nullptr
);

// export_probe_scene's scene_hash without building the transport scene, for runtime activation:
// a level read from disc is fingerprinted by its source files, which needs none of the triangles
// or textures the bake traces. Same checks on the light set, images and sky; in-memory fixtures
// (no directory) still take the full export for their structural hash.
std::uint64_t probe_activation_hash(
    const scene::LevelData& level, unsigned light_set, Float3 environment
);
}  // namespace openrac::lighting
