// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What LevelScene keeps to draw its shadow maps: which casters, which cascades, and what a map from
// an earlier frame still holds.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/gpu_draw.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/shadow_atlas.h"
#include "polaris/features/scene/shadow_scroll.h"
#include "polaris/features/scene/sun_shadow.h"
#include "polaris/gpu/texture.h"

namespace openrac::scene {

// Which casters a shadow map draws: all of them, or, for the static shadow cache (R-18), the
// static layers (terrain, ties, shrubs) into the cache or the mobys over a copy of it.
enum class ShadowCasters : std::uint8_t {
    All,
    Static,
    Dynamic,
    StaticOpaque,  // Persistent coverage: opaque, unskinned static layers only.
    DynamicAlpha,  // Mobys and all static coverage that can require alpha testing.
    FarStatic,     // Static nonfloating ties and shrubs, including cutouts.
    FarDynamic,    // Terrain, mobys, animated and floating scenery.
};

// A cache key decision is made before callbacks can change any persistent contents.
struct StaticShadowUpdate {
    std::array<StaticShadowKey, kSunCascades> keys{};  // New complete cache identities.
    std::array<bool, kSunCascades> missed{};           // Rectangles that need redrawing.
    unsigned count = 0;                                // Number of changed cascades.
    unsigned last = 0;                                 // Last changed cascade flushes draw buckets.
    bool fresh = false;                                // A new allocation needs a complete clear.
};

// One shadow map draw_shadow_map draws: the hero's or a sun cascade's, its target, size and
// matrix, the casters it takes, and where in the atlas it goes.
struct ShadowMapRequest {
    unsigned target = 0;                           // A separate map's framebuffer.
    int resolution = 0;                            // The map's side, in texels.
    renderer::Mat4 matrix = renderer::identity();  // World to the map's clip space.
    bool hero = false;                             // The hero's map, not a sun cascade's.
    bool separate_hero = false;                    // The hero's casters have their own map.
    unsigned cascade = kSunCascades;               // The sun cascade; kSunCascades for none.
    int atlas_view = -1;                           // The atlas view; -1 for a separate map.
    bool flush_atlas = false;                      // Draw the atlas's queues at the end.
    ShadowCasters casters = ShadowCasters::All;    // The casters drawn.
    bool cached_terrain = false;                   // Terrain is included in far static depth.
    const std::array<int, 4>* region = nullptr;    // The rectangle drawn; null for all.
};

// One sun cascade's scrolling cache: the static casters kept as the camera moves, redrawn
// only in the strips it exposes, then combined with the moving casters.
struct ScrollingShadow {
    ShadowScrollGrid grid;                           // Where the cache sits in the world.
    ShadowScrollUpdate update;                       // This frame's strips to redraw.
    std::unique_ptr<renderer::FrameBuffer> statics;  // The cached static depth.
    renderer::gpu::Texture combined;                 // Static and moving depth together.
    bool active = false;                             // True when the cascade reads it.
};

// One queued shadow caster draw.
struct ShadowDraw {
    unsigned inputs;                   // The vertex inputs.
    int instances;                     // The instance count.
    renderer::GpuInstanceBatch batch;  // The GPU-culled instances, if any.
    std::uint32_t first, count;        // The index range.
    bool solid, skinning;              // Solid shader; skinned mesh.
    bool floats_on_water;              // Drawn with the water deformation.
    Layer layer;                       // Selects camera-dependent mesh morphing.
    int material, view;                // Its material and atlas view (-1 none).
    std::uint32_t buffers;             // Its mesh buffers (0 the level's).
};

// shadow-far-alternate: the far cascades as the atlas last drew them, and what they were drawn
// for. A frame after one that drew a cascade keeps it while its receivers fit inside it.
struct DrawnCascades {
    SunCascades cascades;
    // The cascades the atlas holds as drawn, one bit each: the last frame's, or with
    // shadow-far-quarter also older ones kept since.
    unsigned fresh = 0;
    bool separate_hero = false;    // The hero's shadow had its own map then.
    std::uint64_t generation = 0;  // m_static_generation then.
    int atlas_size = 0;            // The atlas's side then.
};

struct FarShadowState {
    std::vector<std::uint32_t> casters;
    std::array<float, 4> morph_depth{};
    std::array<float, 2> morph_scale{};
    std::array<std::uint64_t, 3> pack_versions{};
    bool valid = false;
};

// One sun cascade's culling counts this frame, for stats.
struct CascadeCulling {
    std::uint64_t candidates = 0, rejected = 0, submitted = 0, unbounded = 0, compacted_groups = 0;
    std::uint64_t solid_draws = 0, alpha_draws = 0;
};

}  // namespace openrac::scene
