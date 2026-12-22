// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The modern shadow maps, a slice of LevelScene (level_renderer.h): the shadow programs, turning
// the hero and sun shadows on, the per-frame preparation of the hero's map and the sun cascades,
// and the choice of far cascades to keep. Without the shadow atlas (shadow_atlas_renderer.cpp)
// each map is a separate target drawn here.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "renderer/world/gl_world.h"
#include "renderer_shaders.h"
#include "scene/hero_shadow.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/moby_passes.h"
#include "scene/shadow_atlas.h"
#include "scene/shadow_graph.h"
#include "scene/terrain_morph_shader.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace openrac::gl;
using namespace render_detail;

bool LevelScene::make_dry_shadow_programs(bool atlas, std::string& error) {
    auto& programs = atlas ? m_dry_atlas : m_dry_shadow;

    // Build the alpha-tested program (0) and the solid one (1).
    for (unsigned solid = 0; solid < programs.size(); ++solid) {
        // A program already built is kept.
        if (programs[solid].id()) {
            continue;
        }

        // Positions, palettes and alpha coverage are unchanged. Only water deformation,
        // which is disabled for these groups, is absent from the vertex program.
        std::string vertex =
            m_lighting ? m_lighting->dry_shadow_vertex(std::string(shaders::shadow_depth_vert))
                       : std::string(shaders::shadow_depth_vert);
        if (gl::is_vulkan() && gl::enhanced_rendering_available()) {
            vertex = terrain_morph_vertex(std::move(vertex));
        }
        std::string fragment(shaders::hero_shadow_frag);

        // The atlas programs pick their viewport per draw.
        if (atlas) {
            vertex.insert(
                vertex.find('\n') + 1,
                "#extension GL_ARB_shader_viewport_layer_array : require\n"
                "#define OPENRAC_SHADOW_ATLAS 1\n"
            );
        }

        // The solid program writes depth with no texture lookup.
        if (solid) {
            vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
            fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
        }

        // Both programs or neither, so a failure releases them all.
        if (!programs[solid].build(
                std::string(atlas ? "dry atlas shadow " : "dry shadow ")
                    + (solid ? "solid" : "alpha"),
                vertex,
                fragment,
                error
            )) {
            // Release each program of the pair.
            for (auto& shader : programs) {
                shader.release();
            }

            return false;
        }
    }

    return true;
}

bool LevelScene::enable_hero_shadow(bool enabled, std::string& error) {
    // The modern shadows need Vulkan, an enhanced build and the level's lighting registered (its
    // probes are not needed).
    if (enabled && (!enhanced_rendering_available() || !m_lighting)) {
        error = "Modern shadows require Vulkan and an enhanced build";
        return false;
    }

    m_hero_ready = false;
    m_hero_enabled = false;

    // Turning it off needs nothing more.
    if (!enabled) {
        return true;
    }

    // The hero's depth program is built once.
    if (!m_hero_depth.id()
        && !m_hero_depth.build(
            "Ratchet shadow depth",
            deformation_vertex(shaders::shadow_depth_vert),
            shaders::hero_shadow_frag,
            error
        )) {
        return false;
    }

    std::string dry_error;

    // The programs without water deformation are optional; the deforming ones stand in.
    if (!make_dry_shadow_programs(false, dry_error)) {
        log::warn("Dry shadow variants unavailable: {}", dry_error);
    }

    m_hero_enabled = true;

    return true;
}

// Recreate all dependent targets together; no cached depth survives a resolution change.
void LevelScene::set_shadow_quality(renderer::ShadowQuality quality) {
    const auto layout = shadow_atlas_layout(quality);

    // The same size keeps every target as it is.
    if (layout.size == m_shadow_layout.size) {
        return;
    }

    release_target(m_shadow_atlas);
    release_target(m_static_shadow);
    release_target(m_hero_map);

    // Every separate sun map goes too.
    for (auto& map : m_sun_maps) {
        release_target(map);
    }

    release_scrolling_shadows();
    m_static_keys = {};
    m_far_terrain_cache = {};
    m_drawn_cascades.fresh = 0;
    m_shadow_layout = layout;
}

void LevelScene::prepare_shadows(const renderer::FrameInput& input, renderer::RenderState& state) {
    const bool requested =
        (m_sun_enabled && input.sun_pixel_shadow) || (m_hero_enabled && input.hero_pixel_shadow);

    // Atmosphere needs completed maps before sky; disabled shadows need no separate executable
    // plan.
    if (requested && m_lighting && renderer::surface_chain_enabled()
        && !renderer::collecting_surface_chain()) {
        const auto prepared = renderer::run_surface_chain([this, &input, &state] {
            prepare_shadow_passes(input, state);
        });

        // A rejected producer cannot lend shadow readiness to atmosphere or material lighting.
        if (!prepared) {
            m_sun_ready = m_hero_ready = false;
            m_fill_shadow_count = 0;
            m_ship_fill_ready = false;
            throw std::runtime_error(prepared.error().message);
        }

        return;
    }

    prepare_shadow_passes(input, state);
}

void LevelScene::prepare_shadow_passes(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    crash::breadcrumb("shadow maps");
    m_shadow_geometry_indices = {};
    const auto cascades = input.shadow_cascades.bounded();

    // Different splits assign different cascades to the same atlas slots.
    if (m_space_shadows != input.space_shadows || m_shadow_cascades != cascades) {
        m_drawn_cascades.fresh = 0;

        for (auto& scroll : m_scroll_shadows) {
            scroll.grid.invalidate();
        }
    }

    m_space_shadows = input.space_shadows;
    m_shadow_cascades = cascades;
    m_fill_shadow_count = 0;
    m_ship_fill_ready = false;
    set_shadow_quality(input.shadow_quality);
    m_shadow_atlas_active = false;
#if defined(OPENRAC_VULKAN)
    static const bool& atlas_off = stats::probe(
        "OPENRAC_SHADOW_ATLAS_OFF", "Reference: separate shadow targets and per-map submission"
    );
    static const bool& layer_reference = stats::probe(
        "OPENRAC_SHADOW_LAYER_REFERENCE", "Reference: flush shadow buckets after each layer"
    );
    static const bool& detail = stats::probe(
        "OPENRAC_SUN_TIMING_DETAIL", "Detailed cascade/layer GPU timers (higher profiling overhead)"
    );

    // The atlas needs the GPU-driven path. Devices without shader viewport indexing
    // record each rectangle using a conventional viewport and scissor.
    if (!atlas_off && !layer_reference && !detail && (m_sun_enabled || m_hero_enabled) && m_lighting
        && gpu_driven()) {
        std::string error;

        m_shadow_atlas_active = make_shadow_atlas(error);

        // Without the atlas the maps are drawn as separate targets.
        if (!m_shadow_atlas_active) {
            log::warn("shadow atlas unavailable: {}", error);
        }
    }
#endif
    // Without the atlas its targets and the static cache's keys are dropped.
    if (!m_shadow_atlas_active) {
        release_target(m_shadow_atlas);
        release_target(m_static_shadow);
        m_static_keys = {};
        m_far_terrain_cache = {};
        m_drawn_cascades.fresh = 0;
    }

    prepare_hero_shadow(input, state);
    prepare_sun_shadow(input, state);

    // The atlas draws every ready map in one target.
    if (m_shadow_atlas_active && (m_hero_ready || m_sun_ready)) {
        draw_shadow_atlas(state);
    }

    // Allocating an atlas changes the framebuffer even before any shadow map is ready to draw.
    glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
    glViewport(0, 0, state.target.width, state.target.height);
    report_shadow_maps();
}

void LevelScene::report_shadow_maps() const {
    stats::gauge("shadow atlas", m_shadow_atlas_active ? 1 : 0);
    stats::gauge("shadow atlas size", m_shadow_layout.size);
    stats::gauge("sun shadow near size", m_shadow_layout.rects[0][2]);
    stats::gauge("hero shadow size", m_shadow_layout.rects[4][2]);
    stats::gauge("space fill cascade", m_fill_shadow_count);
    const auto far_cascade = static_cast<unsigned>(m_shadow_cascades.main - 1);

    stats::gauge("main shadow distance", m_sun_ready ? m_sun_cascades.ends[far_cascade] : 0);
    stats::gauge(
        "fill shadow distance",
        m_sun_ready && m_fill_shadow_count ? m_fill_shadow_ends[m_fill_shadow_count - 1] : 0
    );
    stats::gauge("ship sun map", m_space_shadows && m_ship_shadow_sphere && m_hero_ready ? 1 : 0);
    stats::gauge("ship fill map", m_ship_fill_ready ? 1 : 0);
    stats::gauge("shadow geometry tested indices", double(m_shadow_geometry_indices[0]));
    stats::gauge("shadow geometry rejected indices", double(m_shadow_geometry_indices[1]));
}

void LevelScene::prepare_hero_shadow(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    m_hero_ready = false;
    const bool ship = m_space_shadows && m_ship_shadow_sphere.has_value();

    // No map this frame: off, no hero or ship to centre on, or the indirect or coverage probe
    // view, which shows no direct light.
    if (!m_lighting || !m_hero_enabled || !input.hero_pixel_shadow || (!ship && !m_hero_centre)
        || m_lighting->mode() == 2 || m_lighting->mode() == 4) {
        m_hero_transition = {};
        return;
    }

    aim_hero_shadow(input, ship);
    glActiveTexture(GL_TEXTURE0 + 6);
    glBindTexture(GL_TEXTURE_2D, 0);

    // Without the atlas the hero's map is a separate target drawn now; without its images there
    // is no hero map this frame.
    if (!m_shadow_atlas_active && !draw_separate_hero_map(state)) {
        return;
    }

    m_hero_ready = true;
}

void LevelScene::aim_hero_shadow(const renderer::FrameInput& input, bool ship) {
    const auto direction = m_lighting->sunlight_direction(
        authored_light_direction(false).value_or(renderer::Vec3{0, 0, -1})
    );

    // In space the map follows the ship's hull; elsewhere it follows the hero (`ship` means the
    // hull is there, and without it prepare_hero_shadow draws only with the hero's centre).
    if (ship && m_ship_shadow_sphere) {
        const auto& hull = *m_ship_shadow_sphere;

        m_hero_matrix = ship_shadow_projection({hull[0], hull[1], hull[2]}, hull[3], direction);
        m_hero_airborne = false;
        m_hero_transition = {};
    } else if (m_hero_centre) {
        // The hero's map tilts towards local down while he is in the air.
        const float blend =
            hero_shadow_blend(input.hero_airborne, input.seconds, m_hero_transition);
        const auto projection =
            hero_shadow_projection(*m_hero_centre, direction, blend, m_gravity_centre);

        m_hero_matrix = projection.matrix;
        m_hero_shadow_up = projection.receiver_up;
        m_hero_airborne = input.hero_airborne;

        // Log the map's direction each time the hero takes off or lands.
        if (!m_hero_logged_airborne || *m_hero_logged_airborne != m_hero_airborne) {
            log::info(
                "Ratchet shadow map: {}, travel direction {:.3f} {:.3f} {:.3f}",
                m_hero_airborne ? "airborne/downward" : "grounded/main light",
                projection.direction[0],
                projection.direction[1],
                projection.direction[2]
            );
            m_hero_logged_airborne = m_hero_airborne;
        }
    }
}

bool LevelScene::draw_separate_hero_map(renderer::RenderState& state) {
    // The target object is made once and its images on first use.
    if (!m_hero_map) {
        m_hero_map = std::make_unique<renderer::FrameBuffer>();
    }

    std::string error;

    // Without its images there is no hero map this frame.
    if (!m_hero_map->id()
        && !m_hero_map->create(
            m_shadow_layout.rects[4][2], m_shadow_layout.rects[4][3], error, 1, true
        )) {
        log::warn("hero shadow target unavailable: {}", error);
        return false;
    }

    // Separate hero maps export the same sampled depth contract as the atlas's hero rectangle.
    const auto drawn = shadow_depth_pass(
        "hero shadow map", m_hero_map->id(), ShadowDepthContents::Clear, [this, &state] {
            draw_shadow_map(
                {.target = m_hero_map->id(),
                 .resolution = m_shadow_layout.rects[4][2],
                 .matrix = m_hero_matrix,
                 .hero = true,
                 .separate_hero = false},
                state
            );
        }
    );

    // Do not mark a separate map ready if its depth recording was rejected.
    if (!drawn) {
        throw std::runtime_error(drawn.error().message);
    }

    return true;
}

bool LevelScene::enable_sun_shadow(bool enabled, std::string& error) {
    // The modern shadows need Vulkan, an enhanced build and the level's lighting registered (its
    // probes are not needed).
    if (enabled && (!enhanced_rendering_available() || !m_lighting)) {
        error = "Modern shadows require Vulkan and an enhanced build";
        return false;
    }

    m_sun_enabled = m_sun_ready = false;

    // Turning it off needs nothing more.
    if (!enabled) {
        return true;
    }

    // The alpha-tested depth program, shared with the hero's map, is built once.
    if (!m_hero_depth.id()
        && !m_hero_depth.build(
            "modern shadow depth",
            deformation_vertex(shaders::shadow_depth_vert),
            shaders::hero_shadow_frag,
            error
        )) {
        return false;
    }

    // The solid depth program, for opaque static casters, is built once.
    if (!m_shadow_solid.id()) {
        std::string vertex(deformation_vertex(shaders::shadow_depth_vert));
        std::string fragment(shaders::hero_shadow_frag);

        vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
        fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");

        // Without it the sun shadow stays off.
        if (!m_shadow_solid.build("opaque static shadow depth", vertex, fragment, error)) {
            return false;
        }
    }

    std::string dry_error;

    // The programs without water deformation are optional; the deforming ones stand in.
    if (!make_dry_shadow_programs(false, dry_error)) {
        log::warn("Dry shadow variants unavailable: {}", dry_error);
    }

    m_sun_enabled = true;

    return true;
}

void LevelScene::prepare_sun_shadow(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    m_sun_ready = false;
    m_scroll_requested = false;
    m_kept_cascades = 0;
    // What the last frame drew; a frame that draws none leaves nothing to keep.
    const unsigned fresh = std::exchange(m_drawn_cascades.fresh, 0u);

    // No scrolling cascade is read until it is combined again this frame.
    for (auto& scroll : m_scroll_shadows) {
        scroll.active = false;
    }

    m_sun_culling = {};

    // No cascades this frame: off, or the indirect or coverage probe view.
    if (!m_lighting || !m_sun_enabled || !input.sun_pixel_shadow || m_lighting->mode() == 2
        || m_lighting->mode() == 4) {
        return;
    }

    const auto box = caster_box();

    // A camera sun_cascades cannot use leaves the frame without sun shadows.
    try {
        fit_sun_cascades(input, box);
    } catch (const std::exception&) {
        m_fill_shadow_count = 0;
        m_ship_fill_ready = false;

        // A partial grid update must not survive a frame that never rendered its dirty strips.
        for (auto& scroll : m_scroll_shadows) {
            scroll.grid.invalidate();
        }

        return;
    }  // invalid/transitional camera: leave surfaces lit

    // Outside space some far cascades may be kept from the last frame.
    if (standard_sun_cascades()) {
        m_drawn_cascades.fresh = fresh;
        keep_far_cascades(box[0][0] <= box[1][0]);
    }

    // Unbind the sun maps from their units 7 to 10 before they are written again.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        glActiveTexture(GL_TEXTURE0 + 7 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    // Without the atlas each cascade, the fill and the ship's fill are separate targets drawn now;
    // without their images the sun shadow is off this frame.
    if (!m_shadow_atlas_active && !draw_separate_sun_maps(state)) {
        return;
    }

    m_sun_ready = true;
}

std::array<renderer::Vec3, 2> LevelScene::caster_box() const {
    renderer::Vec3 low{3e38f, 3e38f, 3e38f};
    renderer::Vec3 high{-3e38f, -3e38f, -3e38f};

    // Stable level caster bounds exclude the sky and live mobys.
    for (std::size_t layer = 1; layer < kLayerCount; ++layer) {
        // Live mobys never enlarge the stable level-depth range.
        if (layer == static_cast<std::size_t>(Layer::Mobys)) {
            continue;
        }
        // Each group of the layer.
        for (const auto& group : m_groups[layer]) {
            // A group with no bounds cannot be placed.
            if (!group.bounded) {
                continue;
            }

            // Grow the box on each axis.
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], group.low[k]);
                high[k] = std::max(high[k], group.high[k]);
            }
        }
    }

    return {low, high};
}

void LevelScene::fit_sun_cascades(
    const renderer::FrameInput& input, const std::array<renderer::Vec3, 2>& box
) {
    const auto& [low, high] = box;
    const auto sun_count = static_cast<unsigned>(m_shadow_cascades.main);

    const auto direction = m_lighting->sunlight_direction(
        authored_light_direction(false).value_or(renderer::Vec3{0, 0, -1})
    );

    m_sun_camera = input.culling_camera ? *input.culling_camera : input.camera;
    m_sun_cascades = sun_cascades(
        m_sun_camera,
        direction,
        low,
        high,
        input.sun_shadow_distance,
        input.shadow_quality,
        standard_sun_cascades()
                && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
            ? kFarCascadeSlack
            : 0.f,
        sun_count
    );

#if defined(__ANDROID__) && defined(OPENRAC_VULKAN)
    // Static far depth covers the whole cached projection, so a small camera movement
    // can continue using that exact projection while its current receiver hull still fits.
    // Dynamic casters and lighting then use the same matrix as the retained static depth.
    if (standard_sun_cascades() && m_static_cache_far_only && m_static_shadow
        && m_static_shadow->id() && m_near_shadow_sources_static && m_shadow_atlas_active
        && geometry_morph_active() && !m_scroll_requested && gl::is_vulkan()
        && vkgl::vendor_id() == 0x5143
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
        && !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache)) {
        unsigned held = 0;
        constexpr std::array basis{0, 1, 2, 4, 5, 6, 8, 9, 10};
        for (unsigned i = 1; i < sun_count; ++i) {
            const auto& key = m_static_keys[i];
            const auto& matrix = m_sun_cascades.matrices[i];
            if (!key.valid || key.generation != m_static_generation
                || std::abs(key.matrix[14] - matrix[14]) > 1e-6f
                || !std::all_of(
                    basis.begin(),
                    basis.end(),
                    [&](int at) {
                        return std::abs(key.matrix[at] - matrix[at])
                               <= 2e-6f * std::max(.01f, std::abs(matrix[at]));
                    }
                )
                || !receivers_inside(
                    m_sun_cascades.corners[i], m_sun_cascades.casters[i], key.matrix
                )) {
                continue;
            }
            m_sun_cascades.matrices[i] = key.matrix;
            ++held;
        }
        stats::gauge("far static projection held", double(held));
    }
#endif

    // Fill cascades occupy the slots immediately after the main light.
    if (m_shadow_cascades.fill && m_fill_light_enabled) {
        fit_fill_cascades(input, box);
    }

    static const bool& receiver_culling_off =
        stats::probe("OPENRAC_SUN_RECEIVER_CULL_OFF", "Reference: square shadow-map caster bounds");

    // The reference probe culls casters by the square map alone.
    if (receiver_culling_off) {
        // Draw and cache the same caster footprint, including after a live toggle.
        m_sun_cascades.casters = {};
    }
#if defined(OPENRAC_VULKAN)
    static const bool& scrolling = stats::probe(
        "OPENRAC_SCROLLING_SHADOWS", "Experimental toroidal static caches for the sun cascades"
    );

    // The scrolling caches are an experiment for the atlas on Vulkan, outside space.
    if (standard_sun_cascades() && scrolling && gl::is_vulkan() && m_shadow_atlas_active
        && !geometry_morph_active()) {
        prepare_scrolling_shadows(direction, low, high);
    }
#endif
}

void LevelScene::fit_fill_cascades(
    const renderer::FrameInput& input, const std::array<renderer::Vec3, 2>& box
) {
    const auto fill_direction =
        m_fill_direction_override ? m_fill_direction_override : authored_light_direction(true);

    // A level with no fill light has no fill cascade.
    if (!fill_direction) {
        return;
    }

    const auto sun_count = static_cast<unsigned>(m_shadow_cascades.main);
    const auto fill_count = static_cast<unsigned>(m_shadow_cascades.fill);

    const auto fill = sun_cascades(
        m_sun_camera,
        *fill_direction,
        box[0],
        box[1],
        input.fill_shadow_distance,
        input.shadow_quality,
        0.f,
        fill_count,
        sun_count
    );
    m_fill_direction = fill.travel_direction;
    m_fill_shadow_near = fill.near_distance;
    m_fill_shadow_ends = fill.ends;
    m_fill_shadow_count = fill_count;

    for (unsigned i = 0; i < fill_count; ++i) {
        m_sun_cascades.matrices[sun_count + i] = fill.matrices[i];
        m_sun_cascades.casters[sun_count + i] = fill.casters[i];
    }

    // The ship gets a local fill map when its sun map is ready and the last slot is free.
    if (m_space_shadows && m_hero_ready && m_ship_shadow_sphere
        && world_shadow_count() <= kShipFillShadowSlot) {
        const auto& hull = *m_ship_shadow_sphere;

        m_sun_cascades.matrices[kShipFillShadowSlot] =
            ship_shadow_projection({hull[0], hull[1], hull[2]}, hull[3], m_fill_direction);
        m_ship_fill_ready = true;
    }
}

bool LevelScene::draw_separate_sun_maps(renderer::RenderState& state) {
    const unsigned world_count = world_shadow_count();
    const unsigned map_count = world_count + (m_ship_fill_ready ? 1 : 0);

    // Each map in turn, nearest cascade first.
    for (unsigned map = 0; map < map_count; ++map) {
        const bool ship_fill = map == world_count;
        const unsigned i = ship_fill ? kShipFillShadowSlot : map;

        // The target object is made once and its images on first use.
        if (!m_sun_maps[i]) {
            m_sun_maps[i] = std::make_unique<renderer::FrameBuffer>();
        }

        std::string error;

        // Without its images the sun shadow is off this frame.
        if (!m_sun_maps[i]->id()
            && !m_sun_maps[i]->create(
                m_shadow_layout.rects[i][2], m_shadow_layout.rects[i][2], error, 1, true
            )) {
            log::warn("sun shadow target unavailable: {}", error);
            m_fill_shadow_count = 0;
            m_ship_fill_ready = false;
            return false;
        }

        record_separate_sun_map(i, ship_fill, map + 1 == map_count, state);
    }

    return true;
}

void LevelScene::record_separate_sun_map(
    unsigned i, bool ship_fill, bool last, renderer::RenderState& state
) {
    // Separate cascades remain full clears, then export depth for early/material lighting.
    const auto drawn = shadow_depth_pass(
        "sun cascade map",
        m_sun_maps[i]->id(),
        ShadowDepthContents::Clear,
        [this, &state, i, ship_fill, last] {
            const bool separate_hero =
                !ship_fill
                && (i < static_cast<unsigned>(m_shadow_cascades.main) ? m_hero_ready
                                                                      : m_ship_fill_ready);
            draw_shadow_map(
                {.target = m_sun_maps[i]->id(),
                 .resolution = m_shadow_layout.rects[i][2],
                 .matrix = m_sun_cascades.matrices[i],
                 .hero = ship_fill,
                 .separate_hero = separate_hero,
                 .cascade = i},
                state
            );

            // Counts become available only after the last deferred cascade has recorded.
            if (last) {
                report_sun_culling();
            }
        }
    );

    // Do not mark a separate map ready if its depth recording was rejected.
    if (!drawn) {
        throw std::runtime_error(drawn.error().message);
    }
}

void LevelScene::keep_far_cascades(bool level_bounds) {
    auto& drawn = m_drawn_cascades;
    const unsigned all = (1u << kSunCascades) - 1;

    // Only a cascade the last frame drew into the atlas is kept, never two frames running, and
    // only while what it was drawn for is the same: the static layers, the hero's map, the atlas.
    // Without the level's bounds a cascade's depth range follows the camera; the static and the
    // scrolling caches fill the atlas their own way.
    const bool atlas_compatible = m_shadow_atlas_active && level_bounds && !m_scroll_requested
                                  && drawn.generation == m_static_generation
                                  && drawn.separate_hero == m_hero_ready
                                  && drawn.atlas_size == m_shadow_layout.size;
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
        && !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache)
        && atlas_compatible) {
        choose_kept_cascades();
    }
    keep_unchanged_near_shadow(atlas_compatible);
    keep_unchanged_far_shadows(atlas_compatible);
    stats::gauge("shadow unchanged near", double(m_kept_cascades & 1u));

    // A kept cascade is sampled with the matrix it was drawn with; the others are drawn now.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // A kept cascade takes back what it was drawn with; a drawn one records it.
        if (m_kept_cascades & (1u << i)) {
            m_sun_cascades.matrices[i] = drawn.cascades.matrices[i];
            m_sun_cascades.casters[i] = drawn.cascades.casters[i];
            m_sun_cascades.corners[i] = drawn.cascades.corners[i];
        } else {
            // This cascade is drawn now, with this frame's matrix and volume.
            drawn.cascades.matrices[i] = m_sun_cascades.matrices[i];
            drawn.cascades.casters[i] = m_sun_cascades.casters[i];
            drawn.cascades.corners[i] = m_sun_cascades.corners[i];
        }
    }

    // A kept cascade stays in the atlas: with shadow-far-quarter it may be kept again.
    const unsigned held = renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarQuarter)
                              ? all
                              : (all & ~m_kept_cascades) | 1u;
    drawn.fresh = m_shadow_atlas_active && !m_scroll_requested ? held : 0u;
    drawn.separate_hero = m_hero_ready;
    drawn.generation = m_static_generation;
    drawn.atlas_size = m_shadow_layout.size;
}

bool LevelScene::cascade_still_fits(unsigned i) const {
    const auto& drawn = m_drawn_cascades;

    // Every receiver of this frame's slice inside the drawn cascade: it covers them, casters and
    // filter margin included.
    return (drawn.fresh & (1u << i)) != 0
           && receivers_inside(
               m_sun_cascades.corners[i], drawn.cascades.casters[i], drawn.cascades.matrices[i]
           );
}

void LevelScene::choose_kept_cascades() {
    // Which far cascades to keep depends on the alternation chosen.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarQuarter)) {
        // One far cascade a frame in turn, 1, 2, 1, 3: cascade 1 every other frame, 2 and 3
        // every fourth. Any other that no longer fits is drawn too.
        constexpr unsigned kTurns[4] = {1u << 1, 1u << 2, 1u << 1, 1u << 3};
        const unsigned turn = kTurns[m_far_phase++ % 4];

        // Keep each far cascade whose turn it is not and that still fits.
        for (unsigned i = 1; i < kSunCascades; ++i) {
            // Not its turn, and this frame's receivers still fit what it holds.
            if ((turn & (1u << i)) == 0 && cascade_still_fits(i)) {
                m_kept_cascades |= 1u << i;
            }
        }
    } else if (cascade_still_fits(2) && cascade_still_fits(3)) {
        // The far two together, or cascade 1 in the frames that draw them: each frame draws
        // about as much, and the cascades a frame draws are neighbours in the atlas.
        m_kept_cascades = (1u << 2) | (1u << 3);
    } else if (cascade_still_fits(1)) {
        // Otherwise cascade 1 alone, when the far two must be drawn.
        m_kept_cascades = 1u << 1;
    }
}

void LevelScene::report_sun_culling() const {
    static constexpr const char* kNames[] =
        {"sun cascade 0 culled",
         "sun cascade 1 culled",
         "sun cascade 2 culled",
         "sun cascade 3 culled"};
    std::uint64_t candidates = 0;
    std::uint64_t rejected = 0;
    std::uint64_t submitted = 0;
    std::uint64_t compacted = 0;
    std::uint64_t unbounded = 0;
    std::uint64_t solid_draws = 0;
    std::uint64_t alpha_draws = 0;

    // Sum the cascades' culling counts, and report each one's rejections.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        const auto& count = m_sun_culling[i];

        stats::gauge(kNames[i], static_cast<double>(count.rejected));
        candidates += count.candidates;
        rejected += count.rejected;
        submitted += count.submitted;
        compacted += count.compacted_groups;
        unbounded += count.unbounded;
        solid_draws += count.solid_draws;
        alpha_draws += count.alpha_draws;
    }

    stats::gauge("sun instance candidates", static_cast<double>(candidates));
    stats::gauge("sun instances culled", static_cast<double>(rejected));
    stats::gauge("sun instances submitted", static_cast<double>(submitted));
    stats::gauge("sun solid draws", static_cast<double>(solid_draws));
    stats::gauge("sun alpha draws", static_cast<double>(alpha_draws));
    stats::gauge("sun compacted groups", static_cast<double>(compacted));
    stats::gauge("sun unbounded instances", static_cast<double>(unbounded));
    stats::gauge("shadow geometry tested indices", double(m_shadow_geometry_indices[0]));
    stats::gauge("shadow geometry rejected indices", double(m_shadow_geometry_indices[1]));
}
}  // namespace openrac::scene
