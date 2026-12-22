// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow casters' draw, a slice of LevelScene (level_renderer.h): draw_shadow_map picks the
// casters of one shadow map (a sun cascade, the hero's or the ship's map), culls them by the map
// and the cascade's caster volume, and draws or queues them with the depth programs. Opaque
// ranges with no cutout use the solid program, which reads no texture.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <tuple>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gl_world.h"
#include "renderer_shaders.h"
#include "scene/hero_shadow.h"
#include "scene/level_lighting.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"
#include "scene/moby_passes.h"
#include "scene/shadow_atlas.h"
#include "scene_shaders.h"
#if defined(OPENRAC_VULKAN)
#include "renderer/vulkan/vkgl.h"
#endif

namespace openrac::scene {
using namespace openrac::gl;
using namespace render_detail;

// The state one draw_shadow_map call shares between its steps.
struct LevelScene::ShadowMapPass {
    const ShadowMapRequest& map;   // The map drawn.
    renderer::RenderState& state;  // The frame's render state.
    // The profiling probes: time each cascade's layers on the GPU; opaque static casters take the
    // alpha program; keep every instance of a surviving group; submit in model order, never
    // queued; flush the queues after each layer.
    const bool& detailed_timing;
    const bool& solid_off;
    const bool& culling_off;
    const bool& batch_off;
    const bool& layer_reference;
    const renderer::Shader* program = nullptr;  // The program in use, null before the first.
    int set_skinning = -1;                      // The skinning switch last set, -1 when unknown.
    // The map's four sides, through its region when it has one.
    std::array<std::array<float, 4>, 4> sides{};
    // The cascade's caster volume, null when it has none (or is the hero's map).
    const SunCascades::CasterVolume* volume = nullptr;
    bool gpu = false;                  // The GPU-driven path culls the instances.
    renderer::GpuCullView gpu_view{};  // The GPU's culling view, by the sides or the volume.
    CascadeCulling* counts = nullptr;  // The culling report of a sun cascade, null otherwise.
    bool cached_draws = false;         // Static layers draw their prepared lists.
};

// One group's draws into a shadow map: its instances after culling.
struct LevelScene::ShadowGroupDraw {
    const Group& group;                // The group drawn.
    std::size_t layer = 0;             // Its layer.
    bool moby_layer = false;           // True for the mobys' layer.
    bool skinning = false;             // Skinned by the palette.
    unsigned vao = 0;                  // The vertex array, or a compact copy's.
    int instances = 0;                 // The instances drawn.
    renderer::GpuInstanceBatch batch;  // The GPU-culled instances, if any.
};

namespace {

// Returns the timing report's name for a shadow map: the hero's (`hero`), or sun cascade
// `cascade`, drawn into atlas view `atlas_view`, in a frame with space shadows (`space`) and the
// ship's hull sphere (`ship`).
const char* shadow_pass_name(
    bool hero, unsigned cascade, int atlas_view, bool space, bool ship, bool fill_cascade
) {
    static constexpr const char* kMapNames[] = {"sun0 map", "sun1 map", "sun2 map", "sun3 map"};

    // Name the pass for the timing report: the hero's map, or the ship's maps in space.
    if (hero) {
        const bool fill =
            cascade == kShipFillShadowSlot || atlas_view == static_cast<int>(kShipFillShadowSlot);

        // The ship's maps in space, else the hero's.
        if (space && ship) {
            return fill ? "ship fill shadow" : "ship sun shadow";
        }

        return "Ratchet shadow";
    }

    // Distinguish the fill cascades from the main light in timings.
    if (fill_cascade) {
        return "fill cascade shadow";
    }

    return cascade < kSunCascades ? kMapNames[cascade] : "sun shadow map";
}

}  // namespace

void LevelScene::draw_shadow_map(const ShadowMapRequest& request, renderer::RenderState& state) {
    auto map = request;
    bool sequential_atlas = false;
#if defined(OPENRAC_VULKAN)
    sequential_atlas = map.atlas_view >= 0 && !vkgl::indexed_viewports_supported(5);
    if (sequential_atlas) {
        const auto& rect = m_shadow_layout.rects[map.atlas_view];
        glBindFramebuffer(GL_FRAMEBUFFER, map.target);
        glViewport(rect[0], rect[1], rect[2], rect[3]);
        glEnable(GL_SCISSOR_TEST);
        glScissor(rect[0], rect[1], rect[2], rect[3]);
        // Use the separate-map programs and flush this view's draw list before changing viewport.
        map.atlas_view = -1;
    }
#endif
    static const bool& detailed_timing = stats::probe(
        "OPENRAC_SUN_TIMING_DETAIL", "Detailed cascade/layer GPU timers (higher profiling overhead)"
    );
    static const bool& solid_off = stats::probe(
        "OPENRAC_SHADOW_SOLID_OFF",
        "Profiling reference: alpha-capable shader for opaque static shadow casters"
    );
    static const bool& culling_off = stats::probe(
        "OPENRAC_SUN_INSTANCE_CULL_OFF",
        "Profiling reference: retain every instance in a surviving cascade group"
    );
    static const bool& batch_off =
        stats::probe("OPENRAC_SHADOW_BATCH_OFF", "Reference: submit shadow casters in model order");
    static const bool& layer_reference = stats::probe(
        "OPENRAC_SHADOW_LAYER_REFERENCE", "Reference: flush shadow buckets after each layer"
    );
    const bool ship = m_ship_shadow_sphere.has_value();

    const stats::Scope timing(
        shadow_pass_name(
            map.hero,
            map.cascade,
            request.atlas_view,
            m_space_shadows,
            ship,
            map.cascade >= static_cast<unsigned>(m_shadow_cascades.main)
                && map.cascade < world_shadow_count()
        ),
        request.atlas_view < 0 && (map.hero || !detailed_timing) ? stats::kGpu : 0
    );

    // A separate map sets up and clears its own target; the atlas does that once for all views.
    if (request.atlas_view < 0) {
        begin_separate_shadow_map(map, detailed_timing);
    }

    ShadowMapPass pass{
        map, state, detailed_timing, solid_off, culling_off, batch_off, layer_reference
    };

    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, m_palette);
    glActiveTexture(GL_TEXTURE0);
    cull_shadow_map(pass);
    pass.counts = !map.hero && map.cascade < kSunCascades ? &m_sun_culling[map.cascade] : nullptr;
    pass.cached_draws = renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDrawCache);

    // Each layer but the sky casts; the hero's map draws only the mobys layer.
    for (std::size_t layer = 1; layer < kLayerCount; ++layer) {
        draw_shadow_layer(pass, layer);
    }

    // Depth-only buckets can span layers and, with indexed viewports, maps.
    if (map.atlas_view < 0 || map.flush_atlas) {
        flush_shadow_buckets(pass);
    }

    // A separate map hands the frame's target back; the atlas does that when it finishes.
    if (request.atlas_view < 0) {
        glBindVertexArray(0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
        glViewport(0, 0, state.target.width, state.target.height);
    }
    if (sequential_atlas) {
        glDisable(GL_SCISSOR_TEST);
    }
}

void LevelScene::begin_separate_shadow_map(const ShadowMapRequest& map, bool detailed_timing) {
    glBindFramebuffer(GL_FRAMEBUFFER, map.target);
    glViewport(0, 0, map.resolution, map.resolution);

    // A region limits the clear and the draws to that rectangle.
    if (map.region) {
        glEnable(GL_SCISSOR_TEST);
        glScissor((*map.region)[0], (*map.region)[1], (*map.region)[2], (*map.region)[3]);
    } else {
        // The whole map is drawn.
        glDisable(GL_SCISSOR_TEST);
    }

    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    const stats::Scope clear("shadow clear", !map.hero && detailed_timing ? stats::kGpu : 0);

    glClearDepth(0);
    glClear(GL_DEPTH_BUFFER_BIT);
}

void LevelScene::cull_shadow_map(ShadowMapPass& pass) const {
    const ShadowMapRequest& map = pass.map;

    pass.sides = frustum_sides(
        map.region ? shadow_region_clip(map.matrix, *map.region, map.resolution) : map.matrix
    );

    // Sun cascades on Vulkan cull by the cascade's caster volume when it has one.
    if (gl::is_vulkan() && !map.hero && map.cascade < kSunCascades
        && m_sun_cascades.casters[map.cascade].plane_count) {
        pass.volume = &m_sun_cascades.casters[map.cascade];
    }

    // Only sun cascades report whether the caster volume was used.
    if (!map.hero) {
        stats::gauge("sun receiver culling", pass.volume ? 1 : 0);
    }

    pass.gpu = gpu_driven();
    pass.gpu_view.bypass_ui = false;
    std::copy(pass.sides.begin(), pass.sides.end(), pass.gpu_view.planes.begin());
    pass.gpu_view.plane_count = 4;

    // The GPU culls by the caster volume when the cascade has one.
    if (pass.volume) {
        pass.gpu_view.planes = pass.volume->planes;
        pass.gpu_view.plane_count = pass.volume->plane_count;
    }
}

bool LevelScene::outside_casters(
    const ShadowMapPass& pass, const renderer::Vec3& low, const renderer::Vec3& high
) {
    // The cascade's caster volume when it has one, else the map's sides.
    if (pass.volume) {
        return outside(pass.volume->planes, low, high, pass.volume->plane_count);
    }

    return outside(pass.sides, low, high);
}

void LevelScene::use_shadow_program(ShadowMapPass& pass, bool solid, bool skinning, bool dry) {
    const renderer::Shader* shader = &m_hero_depth;

    // The dry program when there is one, else the solid program or the alpha-tested one.
    if (dry && m_dry_shadow[solid].id()) {
        shader = &m_dry_shadow[solid];
    } else if (solid) {
        shader = &m_shadow_solid;
    }

    // A program switch sets the map's matrix and, for alpha tests, the texture units.
    if (pass.program != shader) {
        shader->use();
        bind_terrain_morph(*shader, Layer::Count);
        glUniformMatrix4fv(shader->uniform("view_projection"), 1, GL_FALSE, pass.map.matrix.data());

        // The solid program samples no texture.
        if (!solid) {
            glUniform1i(shader->uniform("palette_texture"), 1);
            glUniform1i(shader->uniform("tex_T0"), 0);
        }

        pass.program = shader;
        pass.set_skinning = -1;
    }

    // Only the alpha-tested program has the skinning switch.
    if (!solid && pass.set_skinning != int(skinning)) {
        glUniform1i(shader->uniform("skinning"), skinning ? 1 : 0);
        pass.set_skinning = int(skinning);
    }
}

void LevelScene::use_atlas_program(ShadowMapPass& pass, const ShadowDraw& draw, bool dry) {
    const renderer::Shader* shader = &m_atlas_depth;

    // The dry program when there is one, else the solid program or the alpha-tested one.
    if (dry && m_dry_atlas[draw.solid].id()) {
        shader = &m_dry_atlas[draw.solid];
    } else if (draw.solid) {
        shader = &m_atlas_solid;
    }

    // A program switch uploads all five view matrices and the texture units.
    if (pass.program != shader) {
        shader->use();
        bind_terrain_morph(*shader, Layer::Count);
        glUniformMatrix4fv(
            shader->uniform("shadow_view_projection"),
            5,
            GL_FALSE,
            m_shadow_view_projection[0].data()
        );
        glUniform1i(shader->uniform("palette_texture"), 1);
        glUniform1i(shader->uniform("tex_T0"), 0);
        pass.program = shader;
        pass.set_skinning = -1;
    }

    glUniform1i(shader->uniform("shadow_view"), draw.view);

    // Only the alpha-tested program has the skinning switch.
    if (!draw.solid && pass.set_skinning != int(draw.skinning)) {
        glUniform1i(shader->uniform("skinning"), draw.skinning ? 1 : 0);
        pass.set_skinning = int(draw.skinning);
    }
}

void LevelScene::bind_shadow_material(const ShadowMapPass& pass, const ShadowDraw& draw) {
    const auto& shader = *pass.program;
    const Material* material = draw.material >= 0 ? &m_materials[draw.material] : nullptr;

    const auto texture = material && material->image >= 0
                             ? m_textures[static_cast<std::size_t>(material->image)]
                             : m_white;
    glBindTexture(GL_TEXTURE_2D, pass.state.textures.gl_texture(texture));
    glUniform1i(shader.uniform("cutout"), material && material->cutout ? 1 : 0);

    // A draw with no material is fully opaque white.
    if (material) {
        glUniform4fv(shader.uniform("material_colour"), 1, material->colour.data());
    } else {
        // Opaque runs carry no material.
        glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
    }
}

void LevelScene::submit_shadow_draw(
    ShadowMapPass& pass, const ShadowDraw& draw, std::span<const renderer::GpuIndexRange> ranges
) {
#if defined(OPENRAC_VULKAN)
    static const bool clamp_requested = env::flag(env::Var::SunDepthClamp);
    // Atlas batches can mix directional and hero draws. Apply state at submission.
    bool directional = !pass.map.hero;

    // A draw in an atlas view is directional when the view is a sun cascade's.
    if (draw.view >= 0) {
        directional = draw.view < static_cast<int>(world_shadow_count());
    }

    std::optional<vkgl::ScopedDepthClamp> depth_clamp;

    // Depth clamp, when asked for and supported, applies to directional maps only.
    if (clamp_requested && directional && gl::is_vulkan() && gl::depth_clamp_available()) {
        depth_clamp.emplace();
        static const bool logged = [] {
            log::info("Directional shadow depth clamp enabled");
            return true;
        }();
        (void)logged;  // Only its first-use log is wanted.
    }
#endif
    const bool dry = !draw.skinning && !draw.floats_on_water
                     && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDryShaders);

    // Atlas draws pick their view by uniform; separate maps use their own program set.
    if (pass.map.atlas_view >= 0) {
        use_atlas_program(pass, draw, dry);
    } else {
        // A separate map.
        use_shadow_program(pass, draw.solid, draw.skinning, dry);
    }

    // Water deformation comes from the lighting, when there is one.
    if (m_lighting) {
        m_lighting->bind_deformation(*pass.program, draw.floats_on_water);
    }
    set_terrain_morph_enabled(*pass.program, draw.layer);

    glBindVertexArray(draw.vao);

    // Alpha tests need the material's texture and colour; the solid program reads neither.
    if (!draw.solid) {
        bind_shadow_material(pass, draw);
    }

    draw_shadow_command(pass, draw, ranges);
}

void LevelScene::draw_shadow_command(
    ShadowMapPass& pass, const ShadowDraw& draw, std::span<const renderer::GpuIndexRange> ranges
) {
    renderer::FrameStats& frame_stats = pass.state.stats;

    // A command is drawn whole, or as the ranges it was merged with.
    if (ranges.empty()) {
        submit_instances(draw.batch, draw.first, draw.count, draw.instances);
        ++frame_stats.draw_calls;
        frame_stats.triangles += std::uint64_t{draw.count / 3} * draw.instances;
        return;
    }

    // Merged GPU-culled ranges go in one call.
#if defined(OPENRAC_VULKAN)
    // The GPU's instance list must still be live when it is drawn.
    if (!vkgl::draw_gpu_instance_ranges(draw.batch, ranges)) {
        throw std::runtime_error("GPU shadow ranges expired before submission");
    }

    stats::gauge("shadow opaque bulk ranges", double(ranges.size()));
    frame_stats.draw_calls += static_cast<int>(ranges.size());
#endif
}

// True when `next` shares every state of `command` but its index range and its instance group, so
// the two merge. Groups with the same buffers have vertex arrays that read the same vertices, and
// a GPU-driven draw takes its instances from the page.
bool LevelScene::same_draw_state(const ShadowDraw& command, const ShadowDraw& next) {
    return next.buffers == command.buffers && next.view == command.view
           && next.material == command.material && next.skinning == command.skinning
           && next.floats_on_water == command.floats_on_water && next.layer == command.layer
           && next.batch.recording == command.batch.recording
           && next.batch.page == command.batch.page;
}

// Returns one past the run of commands from `at` in `bucket` drawn in one call: only GPU-culled
// commands merge, with geometry culling on.
std::size_t LevelScene::shadow_run_end(const std::vector<ShadowDraw>& bucket, std::size_t at) {
    const auto& command = bucket[at];
    std::size_t end = at + 1;

    // Only GPU-culled commands merge, with geometry culling on.
    if (command.batch
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowGeometryCull)) {
        // Extend the run while the next command shares every state but its range.
        while (end < bucket.size() && same_draw_state(command, bucket[end])) {
            ++end;
        }
    }

    return end;
}

void LevelScene::submit_shadow_run(
    ShadowMapPass& pass, const std::vector<ShadowDraw>& bucket, std::size_t at, std::size_t end
) {
    // A lone command is drawn as it is; a run draws its ranges in one call.
    if (end == at + 1) {
        submit_shadow_draw(pass, bucket[at]);
        return;
    }

    m_shadow_ranges.clear();

    // Gather the run's index ranges, each with its group, and count their triangles.
    for (auto n = at; n < end; ++n) {
        const auto& command = bucket[n];

        m_shadow_ranges.push_back({command.first, command.count, command.batch.group});
        pass.state.stats.triangles += std::uint64_t{command.count / 3} * command.instances;
    }

    submit_shadow_draw(pass, bucket[at], m_shadow_ranges);
}

void LevelScene::flush_shadow_buckets(ShadowMapPass& pass) {
    constexpr const char* kNames[] =
        {"shadow opaque", "shadow unskinned alpha", "shadow skinned alpha"};

    // Each bucket in its fixed order.
    for (std::size_t i = 0; i < m_shadow_draws.size(); ++i) {
        auto& bucket = m_shadow_draws[i];
        std::optional<stats::Scope> timing;

        // Atlas buckets are timed on the GPU when they draw anything.
        if (pass.map.atlas_view >= 0 && !bucket.empty()) {
            timing.emplace(kNames[i], stats::kGpu, std::source_location::current());
        }

        // Depth does not depend on the order: a view's alpha-tested commands with one material are
        // put together, so that they merge.
        if (i != 0
            && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowGeometryCull)) {
            std::ranges::sort(bucket, {}, [](const ShadowDraw& draw) {
                return std::tuple(draw.view, draw.buffers, draw.floats_on_water, draw.material);
            });
        }

        // Take one command and any that can be merged with it; `at` steps past them.
        for (std::size_t at = 0; at < bucket.size();) {
            const std::size_t end = shadow_run_end(bucket, at);

            submit_shadow_run(pass, bucket, at, end);
            at = end;
        }

        bucket.clear();
    }
}

bool LevelScene::shadow_layer_skipped(const ShadowMapPass& pass, std::size_t layer) {
    const bool moby_layer = layer == static_cast<std::size_t>(Layer::Mobys);
    const ShadowCasters casters = pass.map.casters;

    if (casters == ShadowCasters::FarStatic) {
        return layer != static_cast<std::size_t>(Layer::Ties)
               && layer != static_cast<std::size_t>(Layer::Shrubs)
               && !(pass.map.cached_terrain && layer == static_cast<std::size_t>(Layer::Terrain));
    }

    // The hero's map holds the mobys alone; the static shadow cache draws the static layers
    // alone, the atlas over it the mobys.
    return (pass.map.hero && !moby_layer) || (casters == ShadowCasters::Static && moby_layer)
           || (casters == ShadowCasters::Dynamic && !moby_layer)
           || (casters == ShadowCasters::StaticOpaque && moby_layer);
}

void LevelScene::draw_shadow_layer(ShadowMapPass& pass, std::size_t layer) {
    // A layer this map does not take is skipped.
    if (shadow_layer_skipped(pass, layer)) {
        return;
    }

    const bool moby_layer = layer == static_cast<std::size_t>(Layer::Mobys);

    static constexpr const char* kNames[kSunCascades][5] =
        {{"sun0 terrain", "sun0 ties", "sun0 shrubs", "sun0 mobys", "sun0 animated"},
         {"sun1 terrain", "sun1 ties", "sun1 shrubs", "sun1 mobys", "sun1 animated"},
         {"sun2 terrain", "sun2 ties", "sun2 shrubs", "sun2 mobys", "sun2 animated"},
         {"sun3 terrain", "sun3 ties", "sun3 shrubs", "sun3 mobys", "sun3 animated"}};
    // One name for each layer this loop visits: a new layer must add its name here.
    static_assert(std::size(kNames[0]) == kLayerCount - 1);
    std::optional<stats::Scope> layer_pass;

    // Sun cascades time each layer.
    if (!pass.map.hero && pass.map.cascade < kSunCascades) {
        layer_pass.emplace(
            kNames[pass.map.cascade][layer - 1],
            pass.detailed_timing ? stats::kGpu : 0,
            std::source_location::current()
        );
    }

    const bool skinning = moby_layer && m_palette;

    // Each group of the layer is culled, then drawn or queued.
    for (const auto& group : m_groups[layer]) {
        ShadowGroupDraw draw{group, layer, moby_layer, skinning, group.vao, group.count, {}};

        // A group this map takes, with instances left after culling, is drawn.
        if (shadow_group_wanted(pass, draw) && cull_shadow_group(pass, draw)) {
            draw_shadow_group(pass, draw);
        }
    }

    // The layer-reference probe draws each layer's queue before the next layer.
    if (pass.layer_reference && pass.map.atlas_view < 0) {
        flush_shadow_buckets(pass);
    }
}

bool LevelScene::shadow_group_wanted(const ShadowMapPass& pass, const ShadowGroupDraw& draw) const {
    const Group& group = draw.group;
    const ShadowMapRequest& map = pass.map;

    // The hero's map takes the hero's casters only, the sun maps leave them to it when it
    // is separate, and blended groups cast no shadow.
    if ((map.hero && !group.hero_shadow_caster)
        || (!map.hero && map.separate_hero && group.hero_shadow_caster) || group.blend != 0) {
        return false;
    }

    const bool fixed_scenery =
        ((draw.layer == static_cast<std::size_t>(Layer::Ties) && !tie_morphing_model(group.model))
         || draw.layer == static_cast<std::size_t>(Layer::Shrubs)
         || (map.cached_terrain && draw.layer == static_cast<std::size_t>(Layer::Terrain)))
        && !group.floats_on_water;
    if ((map.casters == ShadowCasters::FarStatic && !fixed_scenery)
        || (map.casters == ShadowCasters::FarDynamic && fixed_scenery)) {
        return false;
    }

    const auto coverage = !draw.moby_layer ? m_static_shadow_coverage[m_opaque[group.model]] : 0;

    // The static-opaque pass needs a model with permanent opaque ranges (coverage bit 2).
    if (map.casters == ShadowCasters::StaticOpaque
        && (!group.shadow_solid_instances || !(coverage & 2))) {
        return false;
    }

    // The alpha pass skips static models with no alpha-tested ranges (coverage bit 1).
    return !(
        map.casters == ShadowCasters::DynamicAlpha && !draw.moby_layer
        && group.shadow_solid_instances && !(coverage & 1)
    );
}

bool LevelScene::cull_shadow_group(ShadowMapPass& pass, ShadowGroupDraw& draw) {
    const Group& group = draw.group;

    // Count for the culling report.
    if (pass.counts) {
        pass.counts->candidates += group.count;
    }

    // A group outside the map or the caster volume is dropped whole.
    if (group.bounded && !(draw.moby_layer && pass.culling_off)
        && (outside(pass.sides, group.low, group.high)
            || (pass.volume && outside_casters(pass, group.low, group.high)))) {
        // Count for the culling report.
        if (pass.counts) {
            pass.counts->rejected += group.count;
        }

        return false;
    }

    // On the GPU-driven path the instances are culled on the GPU.
    if (pass.gpu) {
        pass.gpu_view.plane_count = 0;

        // The hero's map and the culling-off probe keep every instance.
        if (!pass.map.hero && !pass.culling_off) {
            pass.gpu_view.plane_count = pass.volume ? pass.volume->plane_count : 4u;
        }

        draw.batch = gpu_batch(group, pass.gpu_view);
    }

    // Without a GPU batch, the instances are culled here one by one.
    if (!draw.batch && !pass.map.hero && !pass.culling_off && !cull_shadow_instances(pass, draw)) {
        return false;
    }

    // Count for the culling report.
    if (pass.counts) {
        pass.counts->submitted += draw.instances;
    }

    return true;
}

bool LevelScene::cull_shadow_instances(ShadowMapPass& pass, ShadowGroupDraw& draw) {
    const Group& group = draw.group;

    m_shadow_survivors.clear();

    // Keep each instance whose caster box may reach the map.
    for (std::size_t i = 0; i < group.cpu_instances.size(); ++i) {
        const auto& bounds = group.caster_bounds[i];

        // An instance with valid bounds outside the casters is dropped.
        if (bounds.valid && outside_casters(pass, bounds.low, bounds.high)) {
            // Count for the culling report.
            if (pass.counts) {
                ++pass.counts->rejected;
            }

            continue;
        }

        // Instances with no valid bounds always survive; count them.
        if (pass.counts && !bounds.valid) {
            ++pass.counts->unbounded;
        }

        m_shadow_survivors.push_back(group.cpu_instances[i]);
    }

    draw.instances = static_cast<int>(m_shadow_survivors.size());

    // A group with every instance culled draws nothing.
    if (!draw.instances) {
        return false;
    }

    // A partly culled group draws from a compact copy holding the survivors.
    if (draw.instances != group.count) {
        Group& compact = shadow_compact_of(group.model);

        // The compact group is made on first use.
        if (!compact.vao) {
            compact = make_group(group.model);
        }

        fill_group(compact, m_shadow_survivors, GL_STREAM_DRAW);
        draw.vao = compact.vao;

        // Count for the culling report.
        if (pass.counts) {
            ++pass.counts->compacted_groups;
        }
    }

    return true;
}

void LevelScene::draw_shadow_group(ShadowMapPass& pass, const ShadowGroupDraw& draw) {
    // Static layers use their prepared draw lists; mobys walk their primitives.
    if (pass.cached_draws && !draw.moby_layer) {
        draw_static_shadow_group(pass, draw);
        return;
    }

    draw_shadow_primitives(pass, draw);
}

void LevelScene::queue_shadow_draw(
    ShadowMapPass& pass, const ShadowGroupDraw& draw, const ShadowDrawRange& range
) {
    const ShadowDraw command{
        draw.vao,
        draw.instances,
        draw.batch,
        range.first,
        range.count,
        range.solid,
        draw.skinning,
        draw.group.floats_on_water,
        draw.layer == static_cast<std::size_t>(Layer::Terrain) ? Layer::Terrain
        : draw.layer == static_cast<std::size_t>(Layer::Ties)
                && tie_morphing_model(draw.group.model)
            ? Layer::Ties
            : Layer::Count,
        range.solid ? -1 : range.material,
        pass.map.atlas_view,
        draw.group.model < m_model_chunk.size() ? m_model_chunk[draw.group.model] : 0
    };

    // Count for the culling report.
    if (pass.counts) {
        // Solid and alpha-tested draws are counted apart.
        if (range.solid) {
            ++pass.counts->solid_draws;
        } else {
            // An alpha-tested draw.
            ++pass.counts->alpha_draws;
        }
    }

    // GPU batches are queued by program to cut switches; the rest draw now.
    if (draw.batch && !pass.batch_off) {
        const unsigned alpha_pass = draw.skinning ? 2 : 1;
        auto& bucket = m_shadow_draws[range.solid ? 0 : alpha_pass];

        // Reserve ahead only when the bucket is full.
        if (bucket.size() == bucket.capacity()) {
            // Atlas buckets can span layers and cascades. Reserve only for buckets
            // that receive draws, then grow geometrically as the queues get denser.
            constexpr std::size_t kInitialDraws = 256;
            const auto size = bucket.size();
            const auto growth = std::min(size, bucket.max_size() - size);

            bucket.reserve(std::max(kInitialDraws, size + growth));
        }

        bucket.push_back(command);
    } else {
        // The CPU culling fallback reuses one compact instance buffer;
        // consume it before the next group can overwrite its contents.
        submit_shadow_draw(pass, command);
    }
}

void LevelScene::draw_static_shadow_group(ShadowMapPass& pass, const ShadowGroupDraw& draw) {
    const Group& group = draw.group;
    const auto model = m_opaque[group.model];
    const ShadowCasters casters = pass.map.casters;

    const bool partition =
        casters == ShadowCasters::StaticOpaque || casters == ShadowCasters::DynamicAlpha;
    const bool solid =
        (!pass.solid_off || partition) && !pass.map.hero && group.shadow_solid_instances;

    // With geometry culling, each chunk is tested against the map's sides.
    if (shadow_geometry_culled(pass, draw, solid)) {
        draw_culled_shadow_geometry(pass, draw, solid);
        return;
    }

    // Without geometry culling, draw the model's prepared ranges.
    for (const auto& range : m_static_shadow_ranges[model][solid ? 1 : 0]) {
        // The static-opaque pass takes solid ranges only, the alpha pass the others.
        if ((casters == ShadowCasters::StaticOpaque && !range.solid)
            || (casters == ShadowCasters::DynamicAlpha && range.solid)) {
            continue;
        }

        queue_shadow_draw(
            pass, draw, {range.first, range.count, range.material, range.solid && !pass.solid_off}
        );
    }
}

bool LevelScene::shadow_geometry_culled(
    const ShadowMapPass& pass, const ShadowGroupDraw& draw, bool solid
) const {
    const Group& group = draw.group;
    const auto& geometry = m_shadow_geometry[m_opaque[group.model]];

    const bool static_geometry =
        renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticGeometryCull);
    const bool terrain_geometry =
        draw.layer == static_cast<std::size_t>(Layer::Terrain) && solid && !pass.solid_off
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowGeometryCull);

    return (static_geometry || terrain_geometry) && !draw.skinning && !group.floats_on_water
           && group.cpu_instances.size() == 1 && !geometry.empty()
           && group.shadow_geometry_bounds.size() == geometry.size()
           && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDryShaders)
           && (pass.map.atlas_view >= 0 ? m_dry_atlas[solid].id() : m_dry_shadow[solid].id());
}

void LevelScene::draw_culled_shadow_geometry(
    ShadowMapPass& pass, const ShadowGroupDraw& draw, bool solid
) {
    const Group& group = draw.group;
    const auto& geometry = m_shadow_geometry[m_opaque[group.model]];
    const ShadowCasters casters = pass.map.casters;

    const bool static_geometry =
        renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowStaticGeometryCull);
    ShadowDrawRange run;

    // Draws the open run, if it has any indices.
    const auto flush_run = [&] {
        // An empty run has nothing to draw.
        if (run.count) {
            queue_shadow_draw(pass, draw, run);
            run = {};
        }
    };

    // Each chunk either joins the run, starts a new one, or is culled.
    for (std::size_t i = 0; i < geometry.size(); ++i) {
        auto range = geometry[i].draw;

        // Instance alpha determines whether an opaque range can omit coverage tests.
        range.solid = range.solid && solid && !pass.solid_off;
        const auto& bounds = group.shadow_geometry_bounds[i];
        const bool permanent = geometry[i].draw.solid && group.shadow_solid_instances;

        // The static-opaque pass takes permanent opaque chunks only, the alpha pass all the
        // others; solid chunks are tested, and alpha ones too with static geometry culling. Map
        // sides only: off-camera occluders remain, and the entire map retains identical depth.
        // Existing bounds include a rounding pad.
        if ((casters == ShadowCasters::StaticOpaque && !permanent)
            || (casters == ShadowCasters::DynamicAlpha && permanent)
            || ((range.solid || static_geometry)
                && count_culled_chunk(pass, range.count, bounds))) {
            flush_run();
            continue;
        }

        // Keep adjacent untextured runs joined when instance alpha requires
        // the coverage shader instead of the solid shader.
        if (run.count && run.solid == range.solid
            && (run.solid || (run.material == -1 && range.material == -1))
            && run.first + run.count == range.first) {
            run.count += range.count;
        } else {
            // Anything else starts a new run.
            flush_run();
            run = range;
        }
    }

    flush_run();
}

bool LevelScene::count_culled_chunk(
    const ShadowMapPass& pass, std::uint32_t count, const CasterBounds& bounds
) {
    m_shadow_geometry_indices[0] += count;

    // A chunk outside the map's sides is culled.
    if (bounds.valid && outside(pass.sides, bounds.low, bounds.high)) {
        m_shadow_geometry_indices[1] += count;
        return true;
    }

    return false;
}

bool LevelScene::primitive_casts(
    const ShadowMapPass& pass, const ShadowGroupDraw& draw, std::uint32_t model, std::size_t pi
) const {
    const auto& primitive = m_models[model].primitives[pi];
    const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];
    const bool opaque = !material.cutout && material.colour[3] >= 1;

    const bool permanent = !draw.moby_layer && draw.group.shadow_solid_instances && opaque
                           && m_shadow_solid_primitives[model][pi];
    const ShadowCasters casters = pass.map.casters;

    // Metal, blended and mostly transparent materials cast no shadow; the static-opaque pass
    // takes permanent opaque primitives only, the alpha pass all the others.
    return !material.metal && !material.blend && material.colour[3] >= .5f
           && !(casters == ShadowCasters::StaticOpaque && !permanent)
           && !(casters == ShadowCasters::DynamicAlpha && permanent);
}

void LevelScene::draw_shadow_primitives(ShadowMapPass& pass, const ShadowGroupDraw& draw) {
    const Group& group = draw.group;
    ShadowDrawRange run;

    // Draws the open run of opaque primitives, if it has any indices.
    const auto flush = [&] {
        // An empty run has nothing to draw.
        if (!run.count) {
            return;
        }

        queue_shadow_draw(pass, draw, {run.first, run.count, -1, run.solid});
        run.count = 0;
    };
    // Opaque depth needs no material texture. Static copies have
    // contiguous indices, allowing entire terrain runs in one draw.
    const auto model = draw.moby_layer ? group.model : m_opaque[group.model];

    // Each primitive either joins the open run, is drawn on its own, or casts no shadow.
    for (std::size_t pi = 0; pi < m_models[model].primitives.size(); ++pi) {
        const auto& primitive = m_models[model].primitives[pi];
        const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];
        const bool opaque = !material.cutout && material.colour[3] >= 1;

        // A primitive this map does not take ends the run.
        if (!primitive_casts(pass, draw, model, pi)) {
            flush();
            continue;
        }

        // Fully opaque primitives with no cutout join the run.
        if (opaque) {
            const bool solid = !pass.solid_off && !pass.map.hero && !draw.moby_layer
                               && group.shadow_solid_instances
                               && m_shadow_solid_primitives[model][pi];

            // A gap in the indices or a change of program starts a new run.
            if (breaks_run(run, primitive.first_index, solid)) {
                flush();
            }

            extend_run(run, primitive.first_index, primitive.index_count, solid);
            continue;
        }

        flush();
        queue_shadow_draw(
            pass, draw, {primitive.first_index, primitive.index_count, primitive.material, false}
        );
    }

    flush();
}
}  // namespace openrac::scene
