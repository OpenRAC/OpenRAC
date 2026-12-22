// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The static shadow cache, a slice of LevelScene (level_renderer.h): static shadow-cache decisions
// and graph-backed updates/copies, retaining the existing cascade keys. The cache is Vulkan only;
// on other back ends draw_cached_cascades draws nothing from it.

#include <memory>
#include <stdexcept>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/textures/pcsx2_pack.h"
#include "renderer/textures/texture_pack.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/shadow_graph.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace gl;

LevelScene::StaticShadowUpdate LevelScene::static_shadow_update(
    unsigned mask, bool far_only
) const {
    StaticShadowUpdate update;
    update.keys = m_static_keys;
    if (!m_static_shadow || !m_static_shadow->id()) {
        update.keys = {};
    }

    update.fresh = !m_static_shadow || !m_static_shadow->id();

    unsigned matrix_changes = 0;
    unsigned volume_changes = 0;
    unsigned generation_changes = 0;

    // Every changed caster view invalidates its rectangle independently of the other cascades.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        if (!(mask & (1u << i))) {
            continue;
        }
        const auto& volume = m_sun_cascades.casters[i];
        auto& key = update.keys[i];

        key.valid = true;
        key.matrix = m_sun_cascades.matrices[i];
        if (!far_only) {
            key.planes = volume.planes;
            key.plane_count = volume.plane_count;
        }
        key.separate_hero = m_hero_ready;
        key.generation = m_static_generation;
        const auto& previous = m_static_keys[i];

        matrix_changes += key.matrix != previous.matrix;
        volume_changes += key.planes != previous.planes || key.plane_count != previous.plane_count;
        generation_changes += key.generation != previous.generation;
        update.missed[i] = update.fresh || !same_static_key(key, previous);

        // The last changed cascade flushes the same shared atlas draw buckets as before.
        if (update.missed[i]) {
            ++update.count;
            update.last = i;
        }
    }

    stats::gauge("shadow static matrix changes", matrix_changes);
    stats::gauge("shadow static volume changes", volume_changes);
    stats::gauge("shadow static generation changes", generation_changes);
    stats::gauge("shadow static fresh target", update.fresh ? 1 : 0);

    return update;
}

bool LevelScene::make_static_shadow_target() {
    // A live cache already has the atlas's dimensions and depth format.
    if (m_static_shadow && m_static_shadow->id()) {
        return true;
    }

    m_static_shadow = std::make_unique<renderer::FrameBuffer>();
    std::string error;

    // Target creation failure selects the atlas's all-caster fallback.
    if (!render_detail::create_shadow_target(*m_static_shadow, m_shadow_layout.size, error)) {
        log::warn("static shadow cache unavailable: {}", error);
        render_detail::release_target(m_static_shadow);
        return false;
    }

    return true;
}

void LevelScene::clear_static_shadow_updates(const StaticShadowUpdate& update) {
    begin_shadow_target(m_static_shadow->id());
    glClearDepth(0);

    // A fresh allocation also needs defined empty hero and unused atlas rectangles.
    if (update.fresh) {
        glClear(GL_DEPTH_BUFFER_BIT);
        return;
    }

    glEnable(GL_SCISSOR_TEST);

    // Changed rectangles are cleared without overwriting any retained static depth.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // Unchanged rectangles retain the previous frame's static depth.
        if (!update.missed[i]) {
            continue;
        }

        const auto& rect = m_shadow_layout.rects[i];

        glScissor(rect[0], rect[1], rect[2], rect[3]);
        glClear(GL_DEPTH_BUFFER_BIT);
    }

    glDisable(GL_SCISSOR_TEST);
}

void LevelScene::record_static_shadow_updates(
    const StaticShadowUpdate& update, renderer::RenderState& state, bool far_only
) {
#if defined(OPENRAC_VULKAN)
    clear_static_shadow_updates(update);
    if (vkgl::indexed_viewports_supported(5)) {
        vkgl::indexed_viewports(m_shadow_layout.rects);
    }

    // Keys are committed only after the phase's existing draw buckets have been recorded.
    for (unsigned i = 0; i < kSunCascades; ++i) {
        // Unchanged rectangles retain the previous frame's static depth.
        if (!update.missed[i]) {
            continue;
        }

        draw_shadow_map(
            {.target = m_static_shadow->id(),
             .resolution = m_shadow_layout.rects[i][2],
             .matrix = m_sun_cascades.matrices[i],
             .hero = false,
             .separate_hero = m_hero_ready,
             .cascade = far_only ? kSunCascades : i,
             .atlas_view = static_cast<int>(i),
             .flush_atlas = i == update.last,
             .casters = far_only ? ShadowCasters::FarStatic : ShadowCasters::Static,
             .cached_terrain = far_only && m_far_terrain_cache.included},
            state
        );
    }

    vkgl::indexed_viewports({});
#else
    (void)update;
    (void)state;
    (void)far_only;
#endif
}

void LevelScene::copy_static_shadow_depth(unsigned mask, bool partial) {
    const auto copied = shadow_depth_copy(
        m_static_shadow->id(),
        m_shadow_atlas->id(),
        [this, mask, partial] {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, m_static_shadow->id());
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_shadow_atlas->id());
            auto copy = [](int x, int y, int w, int h) {
                glBlitFramebuffer(
                    x, y, x + w, y + h, x, y, x + w, y + h, GL_DEPTH_BUFFER_BIT, GL_NEAREST
                );
            };
            if (!partial) {
                copy(0, 0, m_shadow_layout.size, m_shadow_layout.size);
                return;
            }
            for (unsigned i = 0; i < kSunCascades; ++i) {
                if (!(mask & (1u << i))) {
                    continue;
                }
                const auto& rect = m_shadow_layout.rects[i];
                copy(rect[0], rect[1], rect[2], rect[3]);
            }
        },
        partial
    );

    // Do not use the dynamic atlas if its required static-depth copy was not recorded.
    if (!copied) {
        throw std::runtime_error(copied.error().message);
    }
}

unsigned LevelScene::draw_cached_cascades(
    renderer::RenderState& state, unsigned mask, bool far_only
) {
#if defined(OPENRAC_VULKAN)
    const std::array versions{
        renderer::texture_pack::kept_version(),
        renderer::texture_pack::shown_version(),
        renderer::pcsx2_pack::ready_version()
    };
    if (far_only != m_static_cache_far_only || versions != m_static_cache_pack_versions) {
        m_static_keys = {};
        m_static_cache_far_only = far_only;
        m_static_cache_pack_versions = versions;
    }
    const auto update = static_shadow_update(mask, far_only);

    // A warm cache has no writer this frame; its imported contents feed the copy directly.
    if (update.count) {
        // The caller detects the absent cache and renders every caster into a cleared atlas.
        if (!make_static_shadow_target()) {
            return kSunCascades;
        }

        // Partial updates preserve the complete valid image surrounding their dirty rectangles.
        const auto drawn = shadow_depth_pass(
            "static shadow cache updates",
            m_static_shadow->id(),
            update.fresh ? ShadowDepthContents::Clear : ShadowDepthContents::Preserve,
            [this, &state, update, far_only] {
                record_static_shadow_updates(update, state, far_only);
                // Publish only after the queued writer has recorded its complete updates.
                m_static_keys = update.keys;
            },
            ShadowDepthConsumer::Copy
        );

        // Cache keys must not advance after a rejected or incomplete update.
        if (!drawn) {
            throw std::runtime_error(drawn.error().message);
        }
    }

    copy_static_shadow_depth(mask, far_only);
    return update.count;
#else
    (void)state;
    (void)mask;
    (void)far_only;
    return 0;
#endif
}
}  // namespace openrac::scene
