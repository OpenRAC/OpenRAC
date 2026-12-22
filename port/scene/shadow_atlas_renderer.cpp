// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow atlas, a slice of LevelScene (level_renderer.h): its programs and target, and the
// passes that draw the sun cascades and the hero's map into it through indexed viewports, with
// the static cache, scrolling cascades and kept far cascades (shadow_atlas.h) taken into account.
// Vulkan only; other back ends draw separate maps (level_shadows.cpp).

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gl_world.h"
#include "renderer_shaders.h"
#include "scene/hero_shadow.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/moby_passes.h"
#include "scene/shadow_atlas.h"
#include "scene/shadow_graph.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace openrac::gl;
using namespace render_detail;

bool LevelScene::make_shadow_atlas(std::string& error) {
#if defined(OPENRAC_VULKAN)
    const bool indexed = vkgl::indexed_viewports_supported(5);
#else
    const bool indexed = false;
#endif
    // The atlas programs are built once: the alpha-tested one, then the solid one.
    if (indexed && !m_atlas_depth.id()) {
        std::string vertex(deformation_vertex(shaders::shadow_depth_vert));

        vertex.insert(
            vertex.find('\n') + 1,
            "#extension GL_ARB_shader_viewport_layer_array : require\n"
            "#define OPENRAC_SHADOW_ATLAS 1\n"
        );

        // Without the alpha-tested program there is no atlas.
        if (!m_atlas_depth.build("atlas shadow depth", vertex, shaders::hero_shadow_frag, error)) {
            return false;
        }

        std::string fragment(shaders::hero_shadow_frag);

        vertex.insert(vertex.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
        fragment.insert(fragment.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");

        // Both programs or neither, so a failed solid one releases the other.
        if (!m_atlas_solid.build("atlas opaque shadow depth", vertex, fragment, error)) {
            m_atlas_depth.release();
            return false;
        }
    }

    std::string dry_error;

    // The programs without water deformation are optional; the deforming ones stand in.
    if (indexed && !make_dry_shadow_programs(true, dry_error)) {
        log::warn("Dry atlas shadow variants unavailable: {}", dry_error);
    }

    // The target object is made once and its images on first use.
    if (!m_shadow_atlas) {
        m_shadow_atlas = std::make_unique<renderer::FrameBuffer>();
    }

    // Without its images there is no atlas.
    if (!m_shadow_atlas->id()
        && !create_shadow_target(*m_shadow_atlas, m_shadow_layout.size, error)) {
        return false;
    }

    // The reference targets are recreated on demand if the user switches
    // paths; retaining both sets would waste shadow-map storage every frame.
    release_target(m_hero_map);

    // Every separate sun map goes too.
    for (auto& map : m_sun_maps) {
        release_target(map);
    }

    return true;
}

void LevelScene::prepare_shadow_atlas_draws() {
    // Shader bindings reserve unit six for the hero and the next four for sun cascades.
    constexpr unsigned kFirstShadowUnit = 6;

    // Avoid sampling feedback while depth attachments are written again.
    for (unsigned i = 0; i < m_shadow_view_projection.size(); ++i) {
        glActiveTexture(GL_TEXTURE0 + kFirstShadowUnit + i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    glActiveTexture(GL_TEXTURE0);

    // Indexed viewports share one matrix table for the sun cascades and the hero.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        m_shadow_view_projection[i] = m_sun_cascades.matrices[i];
    }

    m_shadow_view_projection[kSunCascades] = m_hero_matrix;

    // Pending commands belong only to this frame's matrices and target allocation.
    for (auto& bucket : m_shadow_draws) {
        bucket.clear();
    }
}

void LevelScene::clear_shadow_atlas(bool discard) {
    glClearDepth(0);

    // Colour has no shadow consumers, so tiled GPUs need not load it.
    if (discard) {
        const GLenum unread = GL_COLOR_ATTACHMENT0;

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &unread);
    }

    // Shadow casters have stencil testing disabled and only declare a depth write.
    glClear(GL_DEPTH_BUFFER_BIT);
}

void LevelScene::record_shadow_atlas(
    unsigned scrolling, bool cache, bool discard, renderer::RenderState& state
) {
#if defined(OPENRAC_VULKAN)
    begin_shadow_target(m_shadow_atlas->id());

    // A copied cache already defines depth; all other paths initialise the entire atlas here.
    if (!cache) {
        clear_shadow_atlas(discard);
    }

    if (vkgl::indexed_viewports_supported(5)) {
        vkgl::indexed_viewports(m_shadow_layout.rects);
    }

    // World views share draw buckets until the final world or local map flushes them.
    if (m_sun_ready) {
        draw_atlas_world_views(scrolling, cache, state);
    }

    // Hero casters stay isolated from the sun maps under the existing shadow system.
    if (m_hero_ready) {
        draw_atlas_hero_map(state);
    }
#else
    (void)scrolling;
    (void)cache;
    (void)discard;
    (void)state;
#endif
}

void LevelScene::draw_atlas_world_views(
    unsigned scrolling, bool cache, renderer::RenderState& state, unsigned views
) {
    // Each indexed viewport keeps the original cascade-specific caster selection.
    const unsigned world_count = world_shadow_count();

    // Draw each world cascade; the last one flushes the buckets unless the hero's map follows.
    for (unsigned i = 0; i < world_count; ++i) {
        if (!(views & (1u << i))) {
            continue;
        }
        auto casters = cache ? ShadowCasters::Dynamic : ShadowCasters::All;

        // Scrolling caches contain only static opaque casters; alpha coverage stays dynamic.
        if (scrolling & (1u << i)) {
            casters = ShadowCasters::DynamicAlpha;
        }

        draw_shadow_map(
            {.target = m_shadow_atlas->id(),
             .resolution = m_shadow_layout.rects[i][2],
             .matrix = m_sun_cascades.matrices[i],
             .hero = false,
             .separate_hero = i < static_cast<unsigned>(m_shadow_cascades.main) ? m_hero_ready
                                                                                : m_ship_fill_ready,
             .cascade = i,
             .atlas_view = static_cast<int>(i),
             .flush_atlas = i + 1 == world_count && !m_hero_ready,
             .casters = casters},
            state
        );
    }

    // In space the ship's fill map takes the last sun rectangle.
    if (m_ship_fill_ready && (views & (1u << kShipFillShadowSlot))) {
        draw_shadow_map(
            {.target = m_shadow_atlas->id(),
             .resolution = m_shadow_layout.rects[kShipFillShadowSlot][2],
             .matrix = m_sun_cascades.matrices[kShipFillShadowSlot],
             .hero = true,
             .separate_hero = false,
             .cascade = kSunCascades,
             .atlas_view = static_cast<int>(kShipFillShadowSlot),
             .flush_atlas = false},
            state
        );
    }
}

void LevelScene::draw_atlas_hero_map(renderer::RenderState& state) {
    draw_shadow_map(
        {.target = m_shadow_atlas->id(),
         .resolution = m_shadow_layout.rects[kSunCascades][2],
         .matrix = m_hero_matrix,
         .hero = true,
         .separate_hero = false,
         .cascade = kSunCascades,
         .atlas_view = static_cast<int>(kSunCascades),
         .flush_atlas = true},
        state
    );
}

namespace {

// The atlas rectangle a pass of some views covers, and its first and last view.
struct ViewsBounds {
    int first = -1;             // The first view, -1 when the pass has none.
    int last = -1;              // The last view.
    std::array<int, 4> rect{};  // The rectangle that holds them: x, y, width and height.
};

// Returns the rectangle that holds the views of `rects` whose bits are set in `views`.
ViewsBounds views_bounds(const std::array<std::array<int, 4>, 5>& rects, unsigned views) {
    ViewsBounds bounds;
    int low_x = 0;
    int low_y = 0;
    int high_x = 0;
    int high_y = 0;

    // The rectangle that holds these views.
    for (int i = 0; i < static_cast<int>(rects.size()); ++i) {
        // Views not in this pass do not count towards its rectangle.
        if (!(views & (1u << i))) {
            continue;
        }

        const auto& r = rects[static_cast<std::size_t>(i)];

        // The first view starts the bounds.
        if (bounds.first < 0) {
            bounds.first = i;
            low_x = r[0];
            low_y = r[1];
            high_x = r[0] + r[2];
            high_y = r[1] + r[3];
        }

        low_x = std::min(low_x, r[0]);
        low_y = std::min(low_y, r[1]);
        high_x = std::max(high_x, r[0] + r[2]);
        high_y = std::max(high_y, r[1] + r[3]);
        bounds.last = i;
    }

    bounds.rect = {low_x, low_y, high_x - low_x, high_y - low_y};

    return bounds;
}

// Clears the atlas rectangle `rect` (x, y, width, height) first and alone: it is all the pass
// covers, so nothing of it is loaded, and the kept cascades beside it are neither loaded nor
// stored. With `discard`, the colour nothing reads is let go and the stencil cleared with the
// depth, or they would be loaded.
void clear_views_rect(const std::array<int, 4>& rect, bool discard) {
    // The colour nothing reads is let go.
    if (discard) {
        const GLenum unread = GL_COLOR_ATTACHMENT0;

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &unread);
    }

    glEnable(GL_SCISSOR_TEST);
    glScissor(rect[0], rect[1], rect[2], rect[3]);
    glClearDepth(0);
    glClear(discard ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

}  // namespace

void LevelScene::record_shadow_atlas_views(
    unsigned views, bool discard, renderer::RenderState& state, unsigned static_cached
) {
#if defined(OPENRAC_VULKAN)
    begin_shadow_target(m_shadow_atlas->id());
    auto rects = m_shadow_layout.rects;
    const ViewsBounds bounds = views_bounds(rects, views);
    const int first = bounds.first;

    // A pass with no views has nothing to clear or draw.
    if (first < 0) {
        return;
    }

    // A view the pass leaves alone takes a drawn one's rectangle: a draw counts as writing every
    // indexed viewport, and the pass must cover no kept cascade.
    for (std::size_t i = 0; i < rects.size(); ++i) {
        // Only views outside this pass are moved.
        if (!(views & (1u << i))) {
            rects[i] = rects[static_cast<std::size_t>(first)];
        }
    }

    // All far views of this group were copied from static depth, or none were.
    if (!(views & static_cached)) {
        clear_views_rect(bounds.rect, discard);
    }
    if (vkgl::indexed_viewports_supported(5)) {
        vkgl::indexed_viewports(rects);
    }

    // The pass's last view flushes the draw buckets its views share.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // Sun cascades not in this pass are kept from an earlier frame.
        if (!(views & (1u << i))) {
            continue;
        }

        draw_shadow_map(
            {.target = m_shadow_atlas->id(),
             .resolution = m_shadow_layout.rects[i][2],
             .matrix = m_sun_cascades.matrices[i],
             .hero = false,
             .separate_hero = m_hero_ready,
             .cascade = i,
             .atlas_view = static_cast<int>(i),
             .flush_atlas = static_cast<int>(i) == bounds.last,
             .casters =
                 (static_cached & (1u << i)) ? ShadowCasters::FarDynamic : ShadowCasters::All,
             .cached_terrain = m_far_terrain_cache.included},
            state
        );
    }

    // Bit 4 asks for the hero's map, which flushes the buckets last.
    if (views & (1u << kSunCascades)) {
        draw_atlas_hero_map(state);
    }
#else
    (void)views;
    (void)discard;
    (void)state;
    (void)static_cached;
#endif
}

void LevelScene::finish_shadow_atlas(bool discard, const renderer::RenderState& state) {
#if defined(OPENRAC_VULKAN)
    vkgl::indexed_viewports({});
#endif
    glBindVertexArray(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    // Only depth feeds lighting; dropping colour/stencil does not invalidate exported depth.
    if (discard) {
        const GLenum unread[] = {GL_COLOR_ATTACHMENT0, GL_STENCIL_ATTACHMENT};

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, unread);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
    glViewport(0, 0, state.target.width, state.target.height);
}

void LevelScene::draw_shadow_atlas(renderer::RenderState& state) {
#if defined(OPENRAC_VULKAN)
    const stats::Scope pass("shadow atlas", stats::kGpu);
    const auto before = state.stats;

    prepare_shadow_atlas_draws();
    const unsigned scrolling = m_sun_ready && m_scroll_requested && !geometry_morph_active()
                                   ? update_scrolling_shadows(state)
                                   : 0;
    bool cache = standard_sun_cascades() && !scrolling && m_sun_ready && !geometry_morph_active()
                 && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache);
    const unsigned world_count = world_shadow_count();
    unsigned rerendered = m_sun_ready ? world_count : 0;

    // Allocation failure must draw all casters rather than treating missing cached depth as valid.
    if (cache) {
        rerendered = draw_cached_cascades(state);
        cache = m_static_shadow && m_static_shadow->id();
    }

    const bool discard =
        glInvalidateFramebuffer != nullptr
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowAtlasDiscard);
    const unsigned kept = m_sun_ready && !cache && !scrolling ? m_kept_cascades : 0;

    bool far_cache = false;
#if defined(__ANDROID__)
    // Morphing terrain cannot use the original all-static cache. Keep only immutable
    // scenery in the far rectangles, and leave terrain and live casters to the dynamic pass.
    far_cache = !cache && !scrolling && m_sun_ready && standard_sun_cascades()
                && geometry_morph_active() && m_near_shadow_sources_static
                && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
                && !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache)
                && vkgl::vendor_id() == 0x5143;
#endif
    if (m_far_terrain_cache.update(
            far_cache, m_terrain_morph_depth, m_terrain_morph_scale, m_terrain_lod_revision
        )) {
        // Changing caster membership invalidates every cached rectangle. While moving,
        // terrain stays in the dynamic pass and scenery retains its independent cache.
        m_static_keys = {};
    }
    stats::gauge("far cached terrain", double(m_far_terrain_cache.included));
    unsigned static_cached = 0;
    const unsigned active_far = (~kept) & 0xeu;
    // With no retained rectangles, let the original path initialise the atlas
    // and draw the full set. Subsequent partial copies always preserve known depth.
    if (far_cache && std::has_single_bit(active_far) && kept) {
        const unsigned updates = draw_cached_cascades(state, active_far, true);
        if (m_static_shadow && m_static_shadow->id()) {
            static_cached = active_far;
            stats::gauge("far static cache updates", double(updates));
            stats::gauge("far static cache reused", double(std::popcount(active_far) - updates));
        }
    }

    if (!cache && !far_cache) {
        release_target(m_static_shadow);
        m_static_keys = {};
    }

    if (kept || static_cached) {
        rerendered = kSunCascades - static_cast<unsigned>(std::popcount(kept));
        record_kept_atlas_passes(kept, discard, state, static_cached);
    } else {
        record_full_atlas_pass(scrolling, cache, discard, state);
    }

    stats::gauge("shadow_far_kept", static_cast<double>(std::popcount(kept)));

    // Compute imports the actual sampled depth exported by the completed atlas phase.
    if (scrolling) {
        combine_scrolling_shadows(scrolling, state);
    }

    finish_atlas_frame(state, discard, before, rerendered);
#else
    (void)state;
#endif
}

void LevelScene::finish_atlas_frame(
    renderer::RenderState& state, bool discard, renderer::FrameStats before, unsigned rerendered
) {
    // Completion runs after every deferred caster, cache copy and composition fallback.
    const auto finished =
        shadow_depth_ready(m_shadow_atlas->id(), [this, &state, discard, before, rerendered] {
            complete_shadow_atlas(state, discard, before, rerendered);
        });

    // An incomplete final phase cannot expose the atlas as ready.
    if (!finished) {
        throw std::runtime_error(finished.error().message);
    }

    // Publish the same final bindings during preparation; attachment invalidation stays deferred.
    glBindVertexArray(0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
    glViewport(0, 0, state.target.width, state.target.height);
}

void LevelScene::record_kept_atlas_passes(
    unsigned kept, bool discard, renderer::RenderState& state, unsigned static_cached
) {
    // Record one pass per group of adjacent views to redraw.
    for (const unsigned views : shadow_atlas_redraw_groups(kept, m_hero_ready)) {
        // Unused group slots are 0.
        if (!views) {
            continue;
        }

        auto record = [&](unsigned group) {
            const auto drawn = shadow_depth_pass(
                "dynamic shadow atlas",
                m_shadow_atlas->id(),
                ShadowDepthContents::PreserveSeparate,
                [this, &state, group, discard, static_cached] {
                    record_shadow_atlas_views(group, discard, state, static_cached);
                }
            );
            if (!drawn) {
                throw std::runtime_error(drawn.error().message);
            }
        };
#if defined(OPENRAC_VULKAN)
        if (!vkgl::indexed_viewports_supported(5)
            || ((views & static_cached) && (views & ~static_cached))) {
            for (unsigned i = 0; i < kSunCascades + 1; ++i) {
                if (views & (1u << i)) {
                    record(1u << i);
                }
            }
            continue;
        }
#endif
        record(views);
    }
}

void LevelScene::record_full_atlas_pass(
    unsigned scrolling, bool cache, bool discard, renderer::RenderState& state
) {
#if defined(OPENRAC_VULKAN)
    if (!vkgl::indexed_viewports_supported(5)) {
        // Keep each cascade in a bounded render pass. Adreno allocates binning data for
        // every primitive in a pass, and combining the four cascades can exhaust memory.
        if (!cache) {
            const auto cleared = shadow_depth_pass(
                "clear shadow atlas",
                m_shadow_atlas->id(),
                ShadowDepthContents::Clear,
                [this, discard] {
                    begin_shadow_target(m_shadow_atlas->id());
                    clear_shadow_atlas(discard);
                }
            );
            if (!cleared) {
                throw std::runtime_error(cleared.error().message);
            }
        }
        for (unsigned i = 0; i < kSunCascades + 1; ++i) {
            if ((i == kSunCascades && !m_hero_ready)
                || (i < kSunCascades && !(m_sun_ready && i < world_shadow_count())
                    && !(m_ship_fill_ready && i == kShipFillShadowSlot))) {
                continue;
            }
            const auto drawn = shadow_depth_pass(
                "shadow atlas view",
                m_shadow_atlas->id(),
                ShadowDepthContents::PreserveSeparate,
                [this, &state, i, scrolling, cache] {
                    begin_shadow_target(m_shadow_atlas->id());
                    if (i == kSunCascades) {
                        draw_atlas_hero_map(state);
                    } else {
                        draw_atlas_world_views(scrolling, cache, state, 1u << i);
                    }
                }
            );
            if (!drawn) {
                throw std::runtime_error(drawn.error().message);
            }
        }
        return;
    }
#endif
    // The scoped callback preserves bucket batching and its existing last-cascade flush.
    const auto drawn = shadow_depth_pass(
        "dynamic shadow atlas",
        m_shadow_atlas->id(),
        cache ? ShadowDepthContents::Preserve : ShadowDepthContents::Clear,
        [this, &state, scrolling, cache, discard] {
            record_shadow_atlas(scrolling, cache, discard, state);
        }
    );

    // A rejected graph must not advertise an atlas ready for lighting.
    if (!drawn) {
        throw std::runtime_error(drawn.error().message);
    }
}

void LevelScene::complete_shadow_atlas(
    const renderer::RenderState& state,
    bool discard,
    renderer::FrameStats before,
    unsigned rerendered
) {
    glBindFramebuffer(GL_FRAMEBUFFER, m_shadow_atlas->id());
    finish_shadow_atlas(discard, state);
    report_sun_culling();
    stats::gauge(
        "vk_shadow_draws", static_cast<double>(state.stats.draw_calls - before.draw_calls)
    );
    stats::gauge(
        "vk_shadow_triangles", static_cast<double>(state.stats.triangles - before.triangles)
    );
    stats::gauge("shadow_static_rerenders", static_cast<double>(rerendered));
}

void LevelScene::begin_shadow_target(unsigned framebuffer) {
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, m_shadow_layout.size, m_shadow_layout.size);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
}
}  // namespace openrac::scene
