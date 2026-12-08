// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow casters' draw, a slice of LevelScene (level_renderer.h): draw_shadow_map picks the
// casters of one shadow map (a sun cascade, the hero's or the ship's map), culls them by the map
// and the cascade's caster volume, and draws or queues them with the depth programs. Opaque
// ranges with no cutout use the solid program, which reads no texture.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>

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

void LevelScene::draw_shadow_map(
    unsigned target,
    int resolution,
    const renderer::Mat4& matrix,
    bool hero,
    bool separate_hero,
    renderer::RenderState& state,
    unsigned cascade,
    int atlas_view,
    bool flush_atlas,
    ShadowCasters casters,
    const std::array<int, 4>* region
) {
    static const bool& detailed_timing = stats::probe(
        "OPENRAC_SUN_TIMING_DETAIL", "Detailed cascade/layer GPU timers (higher profiling overhead)"
    );
    static constexpr const char* kMapNames[] = {"sun0 map", "sun1 map", "sun2 map", "sun3 map"};
    const char* pass_name = cascade < kSunCascades ? kMapNames[cascade] : "sun shadow map";

    // Name the pass for the timing report: the hero's map, or the ship's maps in space.
    if (hero) {
        const bool fill =
            cascade == kSpaceShipFill || atlas_view == static_cast<int>(kSpaceShipFill);
        pass_name = m_space_shadows && m_ship_shadow_sphere
                        ? (fill ? "ship fill shadow" : "ship sun shadow")
                        : "Ratchet shadow";
    } else if (m_space_shadows && cascade == kSpaceFillCascade) {
        // The space fill cascade has a name of its own.
        pass_name = "space fill shadow";
    }

    const stats::Scope pass(
        pass_name, atlas_view < 0 && (hero || !detailed_timing) ? stats::kGpu : 0
    );

    // A separate map sets up and clears its own target; the atlas does that once for all views.
    if (atlas_view < 0) {
        glBindFramebuffer(GL_FRAMEBUFFER, target);
        glViewport(0, 0, resolution, resolution);

        // A region limits the clear and the draws to that rectangle.
        if (region) {
            glEnable(GL_SCISSOR_TEST);
            glScissor((*region)[0], (*region)[1], (*region)[2], (*region)[3]);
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
        {
            const stats::Scope clear("shadow clear", !hero && detailed_timing ? stats::kGpu : 0);
            glClearDepth(0);
            glClear(GL_DEPTH_BUFFER_BIT);
        }
    }

    const renderer::Shader* program = nullptr;
    int set_skinning = -1;

    static const bool& solid_off = stats::probe(
        "OPENRAC_SHADOW_SOLID_OFF",
        "Profiling reference: alpha-capable shader for opaque static shadow casters"
    );
    // Binds the separate-map program for `solid`, `skinning` and `dry` (no water deformation),
    // setting its uniforms only when the program or the skinning flag changes.
    const auto use = [&](bool solid, bool skinning, bool dry) {
        const auto& shader = dry && m_dry_shadow[solid].id() ? m_dry_shadow[solid]
                             : solid                         ? m_shadow_solid
                                                             : m_hero_depth;

        // A program switch sets the map's matrix and, for alpha tests, the texture units.
        if (program != &shader) {
            shader.use();
            glUniformMatrix4fv(shader.uniform("view_projection"), 1, GL_FALSE, matrix.data());

            // The solid program samples no texture.
            if (!solid) {
                glUniform1i(shader.uniform("palette_texture"), 1);
                glUniform1i(shader.uniform("tex_T0"), 0);
            }

            program = &shader;
            set_skinning = -1;
        }

        // Only the alpha-tested program has the skinning switch.
        if (!solid && set_skinning != int(skinning)) {
            glUniform1i(shader.uniform("skinning"), skinning ? 1 : 0);
            set_skinning = int(skinning);
        }
    };
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, m_palette);
    glActiveTexture(GL_TEXTURE0);
    const auto sides =
        frustum_sides(region ? shadow_region_clip(matrix, *region, resolution) : matrix);
    const auto* volume = gl::is_vulkan() && !hero && cascade < kSunCascades
                                 && m_sun_cascades.casters[cascade].plane_count
                             ? &m_sun_cascades.casters[cascade]
                             : nullptr;
    // Returns whether a box lies outside the casters this map needs: the cascade's caster volume
    // when it has one, else the map's sides.
    const auto outside_casters = [&](const renderer::Vec3& low, const renderer::Vec3& high) {
        return volume ? outside(volume->planes, low, high, volume->plane_count)
                      : outside(sides, low, high);
    };

    // Only sun cascades report whether the caster volume was used.
    if (!hero) {
        stats::gauge("sun receiver culling", volume ? 1 : 0);
    }

    const bool gpu = gpu_driven();
    renderer::GpuCullView gpu_view;

    gpu_view.bypass_ui = false;
    std::copy(sides.begin(), sides.end(), gpu_view.planes.begin());
    gpu_view.plane_count = 4;

    // The GPU culls by the caster volume when the cascade has one.
    if (volume) {
        gpu_view.planes = volume->planes;
        gpu_view.plane_count = volume->plane_count;
    }

    static const bool& culling_off = stats::probe(
        "OPENRAC_SUN_INSTANCE_CULL_OFF",
        "Profiling reference: retain every instance in a surviving cascade group"
    );
    auto* counts = !hero && cascade < kSunCascades ? &m_sun_culling[cascade] : nullptr;

    static const bool& batch_off =
        stats::probe("OPENRAC_SHADOW_BATCH_OFF", "Reference: submit shadow casters in model order");
    const bool cached_draws =
        renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDrawCache);
    auto& shadow_draws = m_shadow_draws;

    // Draws one queued or direct command: binds its program, deformation, texture and material,
    // then draws it whole or as the GPU-culled `ranges`.
    const auto submit = [&](const ShadowDraw& draw,
                            std::span<const renderer::GpuIndexRange> ranges = {}) {
#if defined(OPENRAC_VULKAN)
        static const bool clamp_requested = env::flag(env::Var::SunDepthClamp);

        // Atlas batches can mix directional and hero draws. Apply state at submission.
        const bool directional =
            draw.view < 0
                ? !hero
                : draw.view < static_cast<int>(m_space_shadows ? kSpaceShipFill : kSunCascades);
        std::optional<vkgl::ScopedDepthClamp> depth_clamp;

        // Depth clamp, when asked for and supported, applies to directional maps only.
        if (clamp_requested && directional && gl::is_vulkan() && gl::depth_clamp_available()) {
            depth_clamp.emplace();
            static const bool logged = [] {
                log::info("Directional shadow depth clamp enabled");
                return true;
            }();
            (void)logged;
        }
#endif
        const bool dry =
            !draw.skinning && !draw.floats_on_water
            && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDryShaders);

        // Atlas draws pick their view by uniform; separate maps use their own program set.
        if (atlas_view >= 0) {
            const auto& shader = dry && m_dry_atlas[draw.solid].id() ? m_dry_atlas[draw.solid]
                                 : draw.solid                        ? m_atlas_solid
                                                                     : m_atlas_depth;

            // A program switch uploads all five view matrices and the texture units.
            if (program != &shader) {
                shader.use();
                glUniformMatrix4fv(
                    shader.uniform("shadow_view_projection"),
                    5,
                    GL_FALSE,
                    m_shadow_view_projection[0].data()
                );
                glUniform1i(shader.uniform("palette_texture"), 1);
                glUniform1i(shader.uniform("tex_T0"), 0);
                program = &shader;
                set_skinning = -1;
            }

            glUniform1i(shader.uniform("shadow_view"), draw.view);

            // Only the alpha-tested program has the skinning switch.
            if (!draw.solid && set_skinning != int(draw.skinning)) {
                glUniform1i(shader.uniform("skinning"), draw.skinning ? 1 : 0);
                set_skinning = int(draw.skinning);
            }
        } else {
            // A separate map.
            use(draw.solid, draw.skinning, dry);
        }

        // Water deformation comes from the lighting, when there is one.
        if (m_lighting) {
            m_lighting->bind_deformation(*program, draw.floats_on_water);
        }

        glBindVertexArray(draw.vao);

        // Alpha tests need the material's texture and colour; the solid program reads neither.
        if (!draw.solid) {
            const auto& shader = *program;
            const Material* material = draw.material >= 0 ? &m_materials[draw.material] : nullptr;

            const auto texture = material && material->image >= 0
                                     ? m_textures[static_cast<std::size_t>(material->image)]
                                     : m_white;
            glBindTexture(GL_TEXTURE_2D, state.textures.gl_texture(texture));
            glUniform1i(shader.uniform("cutout"), material && material->cutout ? 1 : 0);

            // A draw with no material is fully opaque white.
            if (material) {
                glUniform4fv(shader.uniform("material_colour"), 1, material->colour.data());
            } else {
                // Opaque runs carry no material.
                glUniform4f(shader.uniform("material_colour"), 1, 1, 1, 1);
            }
        }

        // A command is drawn whole, or as the ranges it was merged with.
        if (ranges.empty()) {
            submit_instances(draw.batch, draw.first, draw.count, draw.instances);
            ++state.stats.draw_calls;
            state.stats.triangles += std::uint64_t{draw.count / 3} * draw.instances;
        } else {
            // Merged GPU-culled ranges go in one call.
#if defined(OPENRAC_VULKAN)
            // The GPU's instance list must still be live when it is drawn.
            if (!vkgl::draw_gpu_instance_ranges(draw.batch, ranges)) {
                throw std::runtime_error("GPU shadow ranges expired before submission");
            }

            stats::gauge("shadow opaque bulk ranges", double(ranges.size()));
            state.stats.draw_calls += static_cast<int>(ranges.size());

            // Count each range's triangles.
            for (const auto range : ranges) {
                state.stats.triangles += std::uint64_t{range.count / 3} * draw.instances;
            }
#endif
        }
    };
    // Draws every queued command, bucket by bucket (opaque, unskinned alpha, skinned alpha),
    // merging runs of opaque commands that differ only in their index range, and empties them.
    const auto flush_buckets = [&] {
        constexpr const char* names[] =
            {"shadow opaque", "shadow unskinned alpha", "shadow skinned alpha"};

        // Each bucket in its fixed order.
        for (std::size_t i = 0; i < shadow_draws.size(); ++i) {
            auto& bucket = shadow_draws[i];
            std::optional<stats::Scope> timing;

            // Atlas buckets are timed on the GPU when they draw anything.
            if (atlas_view >= 0 && !bucket.empty()) {
                timing.emplace(names[i], stats::kGpu, std::source_location::current());
            }

            // Take one command and any that can be merged with it; `at` steps past them.
            for (std::size_t at = 0; at < bucket.size();) {
                const auto& command = bucket[at];
                std::size_t end = at + 1;

                // Only GPU-culled opaque commands merge, with geometry culling on.
                if (i == 0 && command.batch
                    && renderer::render_opt::enabled(
                        renderer::render_opt::Opt::ShadowGeometryCull
                    )) {
                    // Extend the run while the next command shares every state but its range.
                    for (; end < bucket.size(); ++end) {
                        const auto& next = bucket[end];

                        // Any change of state ends the run.
                        if (next.vao != command.vao || next.view != command.view
                            || next.instances != command.instances
                            || next.skinning != command.skinning
                            || next.floats_on_water != command.floats_on_water
                            || next.batch.recording != command.batch.recording
                            || next.batch.page != command.batch.page
                            || next.batch.group != command.batch.group) {
                            break;
                        }
                    }
                }

                // A lone command is drawn as it is; a run draws its ranges in one call.
                if (end == at + 1) {
                    submit(command);
                } else {
                    m_shadow_ranges.clear();

                    // Gather the run's index ranges.
                    for (auto n = at; n < end; ++n) {
                        m_shadow_ranges.push_back({bucket[n].first, bucket[n].count});
                    }

                    submit(command, m_shadow_ranges);
                }

                at = end;
            }

            bucket.clear();
        }
    };
    static const bool& layer_reference = stats::probe(
        "OPENRAC_SHADOW_LAYER_REFERENCE", "Reference: flush shadow buckets after each layer"
    );

    // Each layer but the sky casts; the hero's map draws only the mobys layer.
    for (std::size_t layer = 1; layer < kLayerCount; ++layer) {
        // The hero's map holds the mobys alone.
        if (hero && layer != static_cast<std::size_t>(Layer::Mobys)) {
            continue;
        }

        const bool moby_layer = layer == static_cast<std::size_t>(Layer::Mobys);

        // The static shadow cache draws the static layers alone, the atlas over it the mobys.
        if ((casters == ShadowCasters::Static && moby_layer)
            || (casters == ShadowCasters::Dynamic && !moby_layer)
            || (casters == ShadowCasters::StaticOpaque && moby_layer)) {
            continue;
        }

        static constexpr const char* kNames[kSunCascades][5] =
            {{"sun0 terrain", "sun0 ties", "sun0 shrubs", "sun0 mobys", "sun0 animated"},
             {"sun1 terrain", "sun1 ties", "sun1 shrubs", "sun1 mobys", "sun1 animated"},
             {"sun2 terrain", "sun2 ties", "sun2 shrubs", "sun2 mobys", "sun2 animated"},
             {"sun3 terrain", "sun3 ties", "sun3 shrubs", "sun3 mobys", "sun3 animated"}};
        // One name for each layer this loop visits: a new layer must add its name here.
        static_assert(std::size(kNames[0]) == kLayerCount - 1);
        std::optional<stats::Scope> layer_pass;

        // Sun cascades time each layer.
        if (!hero && cascade < kSunCascades) {
            layer_pass.emplace(
                kNames[cascade][layer - 1],
                detailed_timing ? stats::kGpu : 0,
                std::source_location::current()
            );
        }

        const bool skinning = layer == static_cast<std::size_t>(Layer::Mobys) && m_palette;

        // Each group of the layer is culled, then drawn or queued.
        for (const auto& group : m_groups[layer]) {
            // The hero's map takes the hero's casters only, the sun maps leave them to it when it
            // is separate, and blended groups cast no shadow.
            if ((hero && !group.hero_shadow_caster)
                || (!hero && separate_hero && group.hero_shadow_caster) || group.blend != 0) {
                continue;
            }

            const auto coverage = !moby_layer ? m_static_shadow_coverage[m_opaque[group.model]] : 0;

            // The static-opaque pass needs a model with permanent opaque ranges (coverage bit 2).
            if (casters == ShadowCasters::StaticOpaque
                && (!group.shadow_solid_instances || !(coverage & 2))) {
                continue;
            }

            // The alpha pass skips static models with no alpha-tested ranges (coverage bit 1).
            if (casters == ShadowCasters::DynamicAlpha && !moby_layer
                && group.shadow_solid_instances && !(coverage & 1)) {
                continue;
            }

            // Count for the culling report.
            if (counts) {
                counts->candidates += group.count;
            }

            // A group outside the map or the caster volume is dropped whole.
            if (group.bounded
                && (outside(sides, group.low, group.high)
                    || (volume && outside_casters(group.low, group.high)))) {
                // Count for the culling report.
                if (counts) {
                    counts->rejected += group.count;
                }

                continue;
            }

            unsigned vao = group.vao;
            int instances = group.count;
            renderer::GpuInstanceBatch batch;

            // On the GPU-driven path the instances are culled on the GPU.
            if (gpu) {
                gpu_view.plane_count = 0;

                // The hero's map and the culling-off probe keep every instance.
                if (!hero && !culling_off) {
                    gpu_view.plane_count = volume ? volume->plane_count : 4u;
                }

                batch = gpu_batch(group, gpu_view);
            }

            // Without a GPU batch, the instances are culled here one by one.
            if (!batch && !hero && !culling_off) {
                m_shadow_survivors.clear();

                // Keep each instance whose caster box may reach the map.
                for (std::size_t i = 0; i < group.cpu_instances.size(); ++i) {
                    const auto& bounds = group.caster_bounds[i];

                    // An instance with valid bounds outside the casters is dropped.
                    if (bounds.valid && outside_casters(bounds.low, bounds.high)) {
                        // Count for the culling report.
                        if (counts) {
                            ++counts->rejected;
                        }

                        continue;
                    }

                    // Instances with no valid bounds always survive; count them.
                    if (counts && !bounds.valid) {
                        ++counts->unbounded;
                    }

                    m_shadow_survivors.push_back(group.cpu_instances[i]);
                }

                instances = static_cast<int>(m_shadow_survivors.size());

                // A group with every instance culled draws nothing.
                if (!instances) {
                    continue;
                }

                // A partly culled group draws from a compact copy holding the survivors.
                if (instances != group.count) {
                    Group& compact = shadow_compact_of(group.model);

                    // The compact group is made on first use.
                    if (!compact.vao) {
                        compact = make_group(group.model);
                    }

                    fill_group(compact, m_shadow_survivors, GL_STREAM_DRAW);
                    vao = compact.vao;

                    // Count for the culling report.
                    if (counts) {
                        ++counts->compacted_groups;
                    }
                }
            }

            // Count for the culling report.
            if (counts) {
                counts->submitted += instances;
            }

            std::uint32_t first = 0, count = 0;
            bool run_solid = false;

            // Draws or queues `size` indices from `start` of this group, with the solid program
            // or the alpha-tested one and `material`.
            const auto draw =
                [&](std::uint32_t start, std::uint32_t size, bool solid, int material) {
                    const ShadowDraw command{
                        vao,
                        instances,
                        batch,
                        start,
                        size,
                        solid,
                        skinning,
                        group.floats_on_water,
                        material,
                        atlas_view
                    };

                    // Count for the culling report.
                    if (counts) {
                        // Solid and alpha-tested draws are counted apart.
                        if (solid) {
                            ++counts->solid_draws;
                        } else {
                            // An alpha-tested draw.
                            ++counts->alpha_draws;
                        }
                    }

                    // GPU batches are queued by program to cut switches; the rest draw now.
                    if (batch && !batch_off) {
                        const unsigned alpha_pass = skinning ? 2 : 1;
                        auto& bucket = shadow_draws[solid ? 0 : alpha_pass];

                        // Reserve ahead only when the bucket is full.
                        if (bucket.size() == bucket.capacity()) {
                            // Atlas buckets can span layers and cascades. Reserve only for buckets
                            // that receive draws, then grow geometrically as the queues get denser.
                            constexpr std::size_t initial_draws = 256;
                            const auto size = bucket.size();
                            const auto growth = std::min(size, bucket.max_size() - size);

                            bucket.reserve(std::max(initial_draws, size + growth));
                        }

                        bucket.push_back(command);
                    } else {
                        // The CPU culling fallback reuses one compact instance buffer;
                        // consume it before the next group can overwrite its contents.
                        submit(command);
                    }
                };

            // Static layers use their prepared draw lists; mobys walk their primitives.
            if (cached_draws && !moby_layer) {
                const auto model = m_opaque[group.model];

                const bool partition = casters == ShadowCasters::StaticOpaque
                                       || casters == ShadowCasters::DynamicAlpha;
                const bool solid =
                    (!solid_off || partition) && !hero && group.shadow_solid_instances;
                const auto& geometry = m_shadow_geometry[model];

                const bool static_geometry = renderer::render_opt::enabled(
                    renderer::render_opt::Opt::ShadowStaticGeometryCull
                );
                const bool terrain_geometry =
                    layer == static_cast<std::size_t>(Layer::Terrain) && solid && !solid_off
                    && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowGeometryCull);
                const bool geometry_cull =
                    (static_geometry || terrain_geometry) && !skinning && !group.floats_on_water
                    && group.cpu_instances.size() == 1 && !geometry.empty()
                    && group.shadow_geometry_bounds.size() == geometry.size()
                    && renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowDryShaders)
                    && (atlas_view >= 0 ? m_dry_atlas[solid].id() : m_dry_shadow[solid].id());

                // With geometry culling, each chunk is tested against the map's sides.
                if (geometry_cull) {
                    ShadowDrawRange run;

                    // Draws the open run, if it has any indices.
                    const auto flush_run = [&] {
                        // An empty run has nothing to draw.
                        if (run.count) {
                            draw(run.first, run.count, run.solid, run.material);
                            run = {};
                        }
                    };

                    // Each chunk either joins the run, starts a new one, or is culled.
                    for (std::size_t i = 0; i < geometry.size(); ++i) {
                        auto range = geometry[i].draw;

                        // Instance alpha determines whether an opaque range can omit coverage
                        // tests.
                        range.solid = range.solid && solid && !solid_off;
                        const auto& bounds = group.shadow_geometry_bounds[i];

                        const bool permanent =
                            geometry[i].draw.solid && group.shadow_solid_instances;

                        // The static-opaque pass takes permanent opaque chunks only, the alpha
                        // pass all the others.
                        if ((casters == ShadowCasters::StaticOpaque && !permanent)
                            || (casters == ShadowCasters::DynamicAlpha && permanent)) {
                            flush_run();
                            continue;
                        }

                        // Solid chunks are tested, and alpha ones too with static geometry culling.
                        if (range.solid || static_geometry) {
                            m_shadow_geometry_indices[0] += range.count;

                            // Map sides only: off-camera occluders remain, and the entire map
                            // retains identical depth. Existing bounds include a rounding pad.
                            if (bounds.valid && outside(sides, bounds.low, bounds.high)) {
                                m_shadow_geometry_indices[1] += range.count;
                                flush_run();
                                continue;
                            }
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
                    continue;
                }

                // Without geometry culling, draw the model's prepared ranges.
                for (const auto& range : m_static_shadow_ranges[model][solid ? 1 : 0]) {
                    // The static-opaque pass takes solid ranges only, the alpha pass the others.
                    if ((casters == ShadowCasters::StaticOpaque && !range.solid)
                        || (casters == ShadowCasters::DynamicAlpha && range.solid)) {
                        continue;
                    }

                    draw(range.first, range.count, range.solid && !solid_off, range.material);
                }

                continue;
            }

            // Draws the open run of opaque primitives, if it has any indices.
            const auto flush = [&] {
                // An empty run has nothing to draw.
                if (!count) {
                    return;
                }

                draw(first, count, run_solid, -1);
                count = 0;
            };
            // Opaque depth needs no material texture. Static copies have
            // contiguous indices, allowing entire terrain runs in one draw.
            const auto model = layer == static_cast<std::size_t>(Layer::Mobys)
                                   ? group.model
                                   : m_opaque[group.model];

            // Each primitive either joins the open run, is drawn on its own, or casts no shadow.
            for (std::size_t pi = 0; pi < m_models[model].primitives.size(); ++pi) {
                const auto& primitive = m_models[model].primitives[pi];
                const auto& material = m_materials[static_cast<std::size_t>(primitive.material)];

                // Metal, blended and mostly transparent materials cast no shadow.
                if (material.metal || material.blend || material.colour[3] < .5f) {
                    flush();
                    continue;
                }

                const bool permanent = !moby_layer && group.shadow_solid_instances
                                       && !material.cutout && material.colour[3] >= 1
                                       && m_shadow_solid_primitives[model][pi];

                // The static-opaque pass takes permanent opaque primitives only, the alpha pass
                // all the others.
                if ((casters == ShadowCasters::StaticOpaque && !permanent)
                    || (casters == ShadowCasters::DynamicAlpha && permanent)) {
                    flush();
                    continue;
                }

                // Fully opaque primitives with no cutout join the run.
                if (!material.cutout && material.colour[3] >= 1) {
                    const bool solid =
                        !solid_off && !hero && layer != static_cast<std::size_t>(Layer::Mobys)
                        && group.shadow_solid_instances && m_shadow_solid_primitives[model][pi];

                    // A gap in the indices or a change of program starts a new run.
                    if (count && (primitive.first_index != first + count || solid != run_solid)) {
                        flush();
                    }

                    // A new run starts at this primitive.
                    if (!count) {
                        first = primitive.first_index;
                        run_solid = solid;
                    }

                    count += primitive.index_count;
                    continue;
                }

                flush();
                draw(primitive.first_index, primitive.index_count, false, primitive.material);
            }

            flush();
        }

        // The layer-reference probe draws each layer's queue before the next layer.
        if (layer_reference && atlas_view < 0) {
            flush_buckets();
        }
    }

    // Depth-only buckets can span layers and, with indexed viewports, maps.
    if (atlas_view < 0 || flush_atlas) {
        flush_buckets();
    }

    // A separate map hands the frame's target back; the atlas does that when it finishes.
    if (atlas_view < 0) {
        glBindVertexArray(0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
        glViewport(0, 0, state.target.width, state.target.height);
    }
}
}  // namespace openrac::scene
