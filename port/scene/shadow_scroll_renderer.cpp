// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The scrolling sun shadows, a slice of LevelScene (level_renderer.h): each cascade keeps its
// static casters in a toroidal map of its own (shadow_scroll.h), redraws only the strips the
// camera exposes, and is combined with the atlas's moving casters each frame. Vulkan only; on
// other back ends make_scrolling_target fails and the cascades are drawn whole.

#include <stdexcept>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/shadow_graph.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/passes/native_compute.h"
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace openrac::gl;

void LevelScene::release_scrolling_shadows() {
    // Free every cascade's targets and forget its grid.
    for (auto& scroll : m_scroll_shadows) {
        // A cascade never drawn has no static target.
        if (scroll.statics) {
            scroll.statics->release();
        }

        glDeleteTextures(1, &scroll.combined);
        scroll = {};
    }

    m_scroll_requested = false;
}

void LevelScene::prepare_scrolling_shadows(
    renderer::Vec3 direction, renderer::Vec3 low, renderer::Vec3 high
) {
    m_scroll_requested = true;
    const bool force = !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowScrollReuse);

    // Freeze each cascade's projection to its scroll grid, snapped to the toroidal image.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        auto& scroll = m_scroll_shadows[i];

        scroll.update = scroll.grid.update(
            m_sun_cascades.matrices[i],
            direction,
            low,
            high,
            m_shadow_layout.rects[i][2],
            m_static_generation,
            force
        );
        m_sun_cascades.matrices[i] = scroll.update.matrix;
        // Cached texels cannot depend on the current camera's receiver footprint.
        m_sun_cascades.casters[i] = {};
    }
}

bool LevelScene::make_scrolling_target(unsigned cascade) {
#if defined(OPENRAC_VULKAN)
    auto& scroll = m_scroll_shadows[cascade];
    const int size = m_shadow_layout.rects[cascade][2];

    // The static target object is made once and its image on first use.
    if (!scroll.statics) {
        scroll.statics = std::make_unique<renderer::FrameBuffer>();
    }

    const bool fresh = !scroll.statics->id() || !scroll.combined;
    std::string error;

    // Without its static target the cascade falls back to a whole redraw.
    if (!scroll.statics->id()
        && !render_detail::create_shadow_target(*scroll.statics, size, error)) {
        log::warn("scrolling shadow cache {} unavailable: {}", cascade, error);
        scroll.grid.invalidate();
        return false;
    }

    // The combined image, static and moving depth together, is made on first use.
    if (!scroll.combined) {
        glGenTextures(1, &scroll.combined);
        glBindTexture(GL_TEXTURE_2D, scroll.combined);

        // Without storage for it the cascade falls back to a whole redraw.
        if (!vkgl::allocate_storage_texture(scroll.combined, 0x822E, size, size)) {  // R32F
            glDeleteTextures(1, &scroll.combined);
            scroll.combined = 0;
            scroll.grid.invalidate();
            return false;
        }

        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    // A new image holds nothing yet, so all of it is drawn.
    if (fresh) {
        scroll.update.full = true;
        scroll.update.regions =
            shadow_scroll_regions(scroll.update.origin, scroll.update.origin, size, true);
    }

    return true;
#else
    (void)cascade;
    return false;
#endif
}

void LevelScene::draw_scrolling_regions(unsigned cascade, renderer::RenderState& state) {
    const auto& scroll = m_scroll_shadows[cascade];
    const int size = m_shadow_layout.rects[cascade][2];

    // Cache hits retain sampled depth without recording an empty attachment pass.
    if (scroll.update.regions.empty()) {
        return;
    }

    const auto grid = scroll.grid;
    const auto update = scroll.update;

    // A rejected or incomplete deferred writer must force a complete refresh on the next frame.
    m_scroll_shadows[cascade].grid.invalidate();
    // A fully covered initial update defines the whole toroidal image; later strips preserve their
    // neighbours.
    const auto drawn = shadow_depth_pass(
        "scrolling static shadow updates",
        scroll.statics->id(),
        scroll.update.full ? ShadowDepthContents::Clear : ShadowDepthContents::Preserve,
        [this, &state, cascade, size, grid, update = update] {
            // Frozen dirty rectangles retain their original toroidal mappings through execution.
            for (const auto& region : update.regions) {
                draw_shadow_map(
                    {.target = m_scroll_shadows[cascade].statics->id(),
                     .resolution = size,
                     .matrix = shadow_scroll_matrix(update, region, size),
                     .hero = false,
                     .separate_hero = m_hero_ready,
                     .cascade = kSunCascades,
                     .atlas_view = -1,
                     .flush_atlas = false,
                     .casters = ShadowCasters::StaticOpaque,
                     .region = &region.physical},
                    state
                );
            }
            m_scroll_shadows[cascade].grid = grid;
        }
    );

    // A pass that could not be recorded leaves the frame unusable.
    if (!drawn) {
        throw std::runtime_error(drawn.error().message);
    }
}

unsigned LevelScene::update_scrolling_shadows(renderer::RenderState& state) {
    const stats::Scope scope("shadow scroll static", stats::kGpu);

    static constexpr const char* kNames[] =
        {"shadow scroll 0 updated texels",
         "shadow scroll 1 updated texels",
         "shadow scroll 2 updated texels",
         "shadow scroll 3 updated texels"};
    std::uint64_t pixels = 0;
    std::uint64_t regions = 0;
    std::uint64_t capacity = 0;
    unsigned mask = 0;
    bool full = false;

    // Redraw each cascade's exposed strips and count what was drawn.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // A cascade without its targets is drawn whole elsewhere and left out of the mask.
        if (!make_scrolling_target(i)) {
            continue;
        }

        draw_scrolling_regions(i, state);
        mask |= 1u << i;
        const auto& update = m_scroll_shadows[i].update;
        std::uint64_t changed = 0;

        // Count the texels redrawn this frame.
        for (const auto& region : update.regions) {
            changed += static_cast<std::uint64_t>(region.physical[2]) * region.physical[3];
        }

        pixels += changed;
        regions += update.regions.size();
        full = full || update.full;
        capacity +=
            static_cast<std::uint64_t>(m_shadow_layout.rects[i][2]) * m_shadow_layout.rects[i][3];
        stats::gauge(kNames[i], static_cast<double>(changed));
    }

    stats::gauge("shadow scroll updated texels", static_cast<double>(pixels));
    stats::gauge("shadow scroll capacity texels", static_cast<double>(capacity));
    stats::gauge("shadow scroll regions", static_cast<double>(regions));
    stats::gauge("shadow scroll full refresh", full ? 1 : 0);

    return mask;
}

void LevelScene::restore_static_casters(unsigned cascade, renderer::RenderState& state) {
    // A failed composition falls back to retained atlas depth plus the missing static
    // opaque casters.
    const auto restored = shadow_depth_pass(
        "shadow composition fallback",
        m_shadow_atlas->id(),
        ShadowDepthContents::Preserve,
        [this, &state, cascade] {
            draw_shadow_map(
                {.target = m_shadow_atlas->id(),
                 .resolution = m_shadow_layout.rects[cascade][2],
                 .matrix = m_sun_cascades.matrices[cascade],
                 .hero = false,
                 .separate_hero = m_hero_ready,
                 .cascade = cascade,
                 .atlas_view = static_cast<int>(cascade),
                 .flush_atlas = true,
                 .casters = ShadowCasters::StaticOpaque},
                state
            );
            m_scroll_shadows[cascade].grid.invalidate();
        }
    );

    // A pass that could not be recorded leaves the frame unusable.
    if (!restored) {
        throw std::runtime_error(restored.error().message);
    }
}

void LevelScene::combine_scrolling_shadows(unsigned mask, renderer::RenderState& state) {
#if defined(OPENRAC_VULKAN)
    const stats::Scope scope("shadow scroll combine", stats::kGpu);
    unsigned active = 0;

    // Combine each scrolling cascade's static depth with its moving casters in the atlas.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // Cascades not in the mask were drawn whole into the atlas.
        if (!(mask & (1u << i))) {
            continue;
        }

        auto& scroll = m_scroll_shadows[i];

        scroll.active = vkgl::combine_shadow_depth(
            scroll.statics->depth_texture(),
            m_shadow_atlas->depth_texture(),
            scroll.combined,
            scroll.update.offset,
            m_shadow_layout.rects[i]
        );

        // Restore static casters in this atlas rectangle if composition fails.
        if (!scroll.active) {
            restore_static_casters(i, state);
        } else {
            // The cascade is read from its combined image.
            ++active;
        }
    }

    stats::gauge("shadow scroll active", active == kSunCascades ? 1 : 0);
    stats::gauge("shadow scroll active cascades", active);
#else
    (void)mask;
    (void)state;
#endif
}
}  // namespace openrac::scene
