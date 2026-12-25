// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reuses the near directional shadow rectangle while its snapped projection, receiver coverage
// and all relevant caster inputs are unchanged.
#include <algorithm>
#include <bit>

#include "common/stats.h"
#include "polaris/assets/textures/pcsx2_pack.h"
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"

namespace openrac::scene {
using namespace render_detail;

// Captures just the built-in caster inputs that change depth or coverage. The exact vector
// comparison avoids a hash collision ever reusing a different shadow. Exclude only casters
// safely outside the same receiver volume; moving objects near its boundary remain part of it.
bool LevelScene::collect_shadow_caster_state(const SunCascades::CasterVolume& volume) {
    auto& words = m_shadow_caster_scratch;

    words.clear();
    auto push = [&](float value) {
        words.push_back(std::bit_cast<std::uint32_t>(value));
    };
    const bool culling_off = stats::probe(
        "OPENRAC_SUN_INSTANCE_CULL_OFF",
        "Reference: retain every instance in a surviving cascade group"
    );

    for (std::size_t layer = 1; layer < m_groups.size(); ++layer) {
        const bool mobys = layer == static_cast<std::size_t>(Layer::Mobys);

        for (const auto& group : m_groups[layer]) {
            if (group.blend != 0 || (m_hero_ready && group.hero_shadow_caster)) {
                continue;
            }

            // A floating caster also depends on the continually evolving water simulation.
            if (group.floats_on_water) {
                return false;
            }

            if (!mobys) {
                continue;  // Static and animated scenery use the generation invalidation.
            }

            if (group.model >= m_models.size()
                || group.caster_bounds.size() != group.cpu_instances.size()) {
                return false;
            }

            if (!culling_off && group.bounded && volume.plane_count) {
                auto low = group.low, high = group.high;

                for (unsigned k = 0; k < 3; ++k) {
                    low[k] -= .05f;
                    high[k] += .05f;
                }

                if (outside(volume.planes, low, high, volume.plane_count)) {
                    continue;
                }
            }

            for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
                const auto& bounds = group.caster_bounds[n];

                if (!culling_off && bounds.valid && volume.plane_count) {
                    auto low = bounds.low, high = bounds.high;

                    for (unsigned k = 0; k < 3; ++k) {
                        low[k] -= .05f;
                        high[k] += .05f;
                    }

                    if (outside(volume.planes, low, high, volume.plane_count)) {
                        continue;
                    }
                }

                const auto& instance = group.cpu_instances[n];

                words.push_back(group.model);

                for (const float value : instance.matrix) {
                    push(value);
                }

                push(instance.tint[3]);
                push(instance.moby_light[3]);
                push(instance.moby_ambient[3]);
                unsigned joints = 0;

                if (m_palette.id() != 0 && instance.palette >= 0) {
                    const auto first = static_cast<std::size_t>(instance.palette);

                    joints = static_cast<unsigned>(std::max(0, m_models[group.model].joints));

                    if (first >= m_palette_data.size() || joints > m_palette_data.size() - first) {
                        return false;
                    }

                    words.push_back(joints);

                    for (const auto& joint : std::span(m_palette_data).subspan(first, joints)) {
                        for (const float value : joint) {
                            push(value);
                        }
                    }
                } else {
                    words.push_back(0);
                }
            }
        }
    }

    return true;
}

void LevelScene::keep_unchanged_near_shadow(bool atlas_compatible) {
    if (!m_near_shadow_sources_static || !m_shadow_atlas_active || m_scroll_requested
        || !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
        || renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache)) {
        m_near_shadow_state_valid = false;
        return;
    }

    const auto& drawn = m_drawn_cascades;
    const auto& old_volume = drawn.cascades.casters[0];
    auto& volume = m_sun_cascades.casters[0];

    // Half a filter margin of extra casters absorbs subtexel camera motion without
    // changing the snapped shadow projection or shadow sampling resolution.
    for (unsigned i = 0; i < volume.plane_count; ++i) {
        volume.planes[i][3] += volume.margin * 0.5f;
    }

    const std::array versions{
        renderer::texture_pack::kept_version(),
        renderer::texture_pack::shown_version(),
        renderer::pcsx2_pack::ready_version()
    };
    const std::array morph_scale{m_terrain_morph_scale, m_tie_morph_scale};

    const bool morph_unchanged = !geometry_morph_active()
                                 || (m_near_shadow_morph_depth == m_terrain_morph_depth
                                     && m_near_shadow_morph_scale == morph_scale);
    const bool fits = near_receivers_inside(
        m_sun_cascades.corners[0],
        old_volume,
        drawn.cascades.matrices[0],
        m_sun_cascades.matrices[0]
    );

    // Compare against exactly the volume used to draw the retained atlas rectangle.
    if (atlas_compatible && (drawn.fresh & 1u) && m_near_shadow_state_valid
        && volume.plane_count != 0 && old_volume.margin == volume.margin && fits && morph_unchanged
        && m_near_shadow_pack_versions == versions && collect_shadow_caster_state(old_volume)
        && m_near_shadow_state == m_shadow_caster_scratch) {
        m_kept_cascades |= 1u;
        return;
    }

    if (!collect_shadow_caster_state(volume)) {
        m_near_shadow_state_valid = false;
        return;
    }

    m_near_shadow_state.swap(m_shadow_caster_scratch);
    m_near_shadow_morph_depth = m_terrain_morph_depth;
    m_near_shadow_morph_scale = morph_scale;
    m_near_shadow_pack_versions = versions;
    m_near_shadow_state_valid = true;
}

// Far maps already alternate their updates. At the scheduled redraw, retain a
// rectangle again only when its exact projection, receiver coverage and caster
// inputs match the last time it was actually drawn.
void LevelScene::keep_unchanged_far_shadows(bool atlas_compatible) {
    unsigned retained = 0;

    if (!m_near_shadow_sources_static || !m_shadow_atlas_active || m_scroll_requested
        || !renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFarAlternate)
        || renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticCache)) {
        for (auto& state : m_far_shadow_states) {
            state.valid = false;
        }

        return;
    }

    const auto& drawn = m_drawn_cascades;

    const std::array versions{
        renderer::texture_pack::kept_version(),
        renderer::texture_pack::shown_version(),
        renderer::pcsx2_pack::ready_version()
    };

    for (unsigned i = 1; i < kSunCascades; ++i) {
        auto& remembered = m_far_shadow_states[i - 1];

        if (!atlas_compatible) {
            remembered.valid = false;
        }

        const unsigned bit = 1u << i;

        // Keep the original alternation for unscheduled rectangles. Their stored
        // states continue to describe the last actual draw.
        if (m_kept_cascades & bit) {
            continue;
        }

        const auto& volume = m_sun_cascades.casters[i];
        const auto& old_volume = drawn.cascades.casters[i];
        const std::array morph_scale{m_terrain_morph_scale, m_tie_morph_scale};

        const bool morph_unchanged = !geometry_morph_active()
                                     || (remembered.morph_depth == m_terrain_morph_depth
                                         && remembered.morph_scale == morph_scale);

        if (atlas_compatible && (drawn.fresh & bit) && remembered.valid && volume.plane_count
            && old_volume.margin == volume.margin && morph_unchanged
            && remembered.pack_versions == versions
            && near_receivers_inside(
                m_sun_cascades.corners[i],
                old_volume,
                drawn.cascades.matrices[i],
                m_sun_cascades.matrices[i]
            )
            && collect_shadow_caster_state(old_volume)
            && remembered.casters == m_shadow_caster_scratch) {
            m_kept_cascades |= bit;
            ++retained;
            continue;
        }

        remembered.valid = collect_shadow_caster_state(volume);

        if (!remembered.valid) {
            continue;
        }

        remembered.casters.swap(m_shadow_caster_scratch);
        remembered.morph_depth = m_terrain_morph_depth;
        remembered.morph_scale = morph_scale;
        remembered.pack_versions = versions;
    }

    stats::gauge("shadow unchanged far", double(retained));
}

}  // namespace openrac::scene
