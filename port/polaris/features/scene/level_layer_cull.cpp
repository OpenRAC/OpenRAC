// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What of a layer is drawn (LevelScene): its culling on the CPU or the GPU, then its draw.

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <stdexcept>

#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/features/scene/level_renderer_internal.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::scene {

using namespace render_detail;

namespace {

// The six culling planes of clip matrix `m`: its four `sides`, then the near and far planes from
// its third and fourth rows.
std::array<std::array<float, 4>, 6> camera_planes(
    const renderer::Mat4& m, const std::array<std::array<float, 4>, 4>& sides
) {
    std::array<std::array<float, 4>, 6> planes{};

    std::copy(sides.begin(), sides.end(), planes.begin());

    // The near and far planes come from the third and fourth rows of the clip matrix.
    for (unsigned k = 0; k < 4; ++k) {
        planes[4][k] = m[k * 4 + 3] + m[k * 4 + 2];
        planes[5][k] = m[k * 4 + 3] - m[k * 4 + 2];
    }

    return planes;
}

}  // namespace

// Draws a layer, sharing camera visibility between passes only while its inputs remain current.
void LevelScene::draw_layer(
    Layer layer,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    std::string_view pass_name,
    bool world_view
) {
    // The sky draws in its own plan; no other layer draws there.
    if (!prepare_layer_frame(layer, input, state)) {
        return;
    }

    const bool colour_batch = !state.depth_prepass && batches_opaque_colour()
                              && (state.opaque_colour_phase >= 0 || state.opaque_colour_batched);
    const bool own_colour_pass =
        !state.depth_prepass && (!pass_name.empty() || !renderer::enhanced_rendering_available());
    const stats::Scope colour(
        layer_name(layer),
        state.depth_prepass || colour_batch || own_colour_pass || layer == Layer::Mobys
                || layer == Layer::Ties
            ? 0
            : stats::kGpu
    );
    auto& camera_counts = m_camera_culling[static_cast<std::size_t>(layer)];

    // An empty layer has nothing to cull or draw, so its camera counts are cleared.
    if (m_groups[static_cast<std::size_t>(layer)].empty()) {
        camera_counts = {};
        return;
    }

    std::optional<stats::Scope> visibility_scope(std::in_place, "camera visibility");
    LayerCulling cull = layer_culling(layer, input);

    prepare_camera_visibility(cull, state, colour_batch && state.opaque_colour_phase != 0);

    // Fresh visibility tests each group's bounds against the camera; reused visibility keeps the
    // last.
    if (!cull.reuse_camera) {
        // Each group with bounds is tested against the camera planes.
        for (std::size_t i = 0; i < m_groups[static_cast<std::size_t>(layer)].size(); ++i) {
            cull_group(cull, i);
        }
    }

    // Only a freshly prepared GPU batch may seed reuse in later passes.
    if (cull.cache_visibility && !cull.reuse_camera) {
        m_camera_visibility[static_cast<std::size_t>(layer)] =
            {cull.view_projection, cull.pvs_mask, cull.recording, cull.camera_culling_off};
    }

    visibility_scope.reset();

    // The camera counts go to the stats overlay when it is on.
    if (stats::enabled()) {
        const auto& names = layer_gauge_names(layer);

        stats::gauge(names.camera_submitted, static_cast<double>(camera_counts.submitted));
        stats::gauge(names.camera_culled, static_cast<double>(camera_counts.rejected));
    }

    draw_culled_layer(
        {layer, input, state, pass_name, world_view, colour_batch, own_colour_pass}, cull
    );
}

// Readies the frame for a layer's draw; false for the sky, drawn here in its own plan.
bool LevelScene::prepare_layer_frame(
    Layer layer, const renderer::FrameInput& input, renderer::RenderState& state
) {
    // Sky owns one scoped shadow/atmosphere/colour plan; levels without sky prepare transport at terrain.
    if (layer == Layer::Sky) {
        draw_sky(input, state, SkyShells::All);
        return false;
    }

    sync_position_stream();

    // The lighting's deformation is updated before any layer draws.
    if (m_lighting) {
        m_lighting->prepare_deformation(input, *this);
    }

    // The mobys' wetness is updated with the joint palette before they draw.
    if (layer == Layer::Mobys && m_lighting) {
        m_lighting->prepare_wetness(input, m_palette.id(), m_wetness_hero);
    }

    // A missing sky bucket must still prepare the same transport before world colour.
    if (layer == Layer::Terrain && !state.depth_prepass && !state.atmosphere_prepared) {
        prepare_atmosphere(input, state);
    }

    // Terrain prepares the world's shadows once a frame, before the first colour pass.
    if (layer == Layer::Terrain && !state.depth_prepass && !state.world_shadows_prepared) {
        prepare_shadows(input, state);
        state.world_shadows_prepared = true;
    }

    return true;
}

// The camera, planes and PVS mask `layer` is culled with this pass.
LayerCulling LevelScene::layer_culling(Layer layer, const renderer::FrameInput& input) {
    LayerCulling cull;
    const auto& cull_camera = input.culling_camera ? *input.culling_camera : input.camera;
    const auto preview = inspection_clip(input);

    cull.layer = layer;
    cull.view_projection =
        preview.value_or(renderer::multiply(cull_camera.projection, cull_camera.view));
    cull.inspection = preview.has_value();
    const bool shadow_inspection = cull.inspection && input.culling_inspection.value_or(0) != 0;

    // The static groups the camera does not see are left out: a level's ties and shrubs are
    // hundreds of draws, most of them behind or beside the camera.
    cull.sides = frustum_sides(cull.view_projection);
    cull.planes = camera_planes(cull.view_projection, cull.sides);
    static const bool& camera_culling_disabled = stats::probe(
        "OPENRAC_CAMERA_INSTANCE_CULL_OFF", "Profiling reference: aggregate-group camera culling"
    );
    // Inspection must show frustum rejection even if a profiling override disables normal culling.
    cull.camera_culling_off = camera_culling_disabled && !cull.inspection;
    static const bool& pvs_off =
        stats::probe("OPENRAC_PVS_OFF", "Profiling reference: disable baked camera visibility");
    // Shadow casters can lie outside the gameplay camera's baked visibility set.
    // A camera the game did not make (input.pvs_bypass) sees what the zone mask would cull, so the
    // mask is not applied: ties, shrubs, mobys and terrain, on the CPU and the GPU path alike.
    const bool skip_pvs = pvs_off || shadow_inspection || input.pvs_bypass;

    cull.pvs_off = pvs_off;
    // A game that gives its own frame mask needs no baked grid (Going Commando's, whose levels
    // have none exported): Pvs::follow takes the game's there.
    cull.use_pvs = !skip_pvs && (!m_pvs.grid.empty() || m_pvs.game.has_value());
    cull.pvs_mask = Pvs::all_visible();

    // With the PVS on, the mask is the camera's cell, followed across frames when history is kept.
    if (cull.use_pvs) {
        cull.pvs_mask = input.keep_pvs_history ? m_pvs.follow(cull_camera.position)
                                               : m_pvs.select(cull_camera.position);
    }

    return cull;
}

// Decides whether `cull`'s layer reuses the last camera visibility (`reuse_camera` before the
// GPU cache is asked), starts fresh visibility otherwise, and sets up the GPU culling view.
void LevelScene::prepare_camera_visibility(
    LayerCulling& cull, const renderer::RenderState& state, bool reuse_camera
) {
    const auto index = static_cast<std::size_t>(cull.layer);

    cull.gpu = gpu_driven();
    cull.cache_visibility =
        cull.gpu && (state.depth_prepass || state.reuse_prepass_depth)
        && renderer::render_opt::enabled(renderer::render_opt::Opt::CameraVisibilityReuse);

    // Recording identity prevents cached batches surviving a frame or readback flush.
    if (cull.cache_visibility) {
        cull.recording = vk::gpu_instance_recording();
    }

    const auto& prepared = m_camera_visibility[index];

    // Even a colour round must rebuild if a readback started another recording.
    if (cull.cache_visibility) {
        reuse_camera = cull.recording != 0 && prepared.recording == cull.recording
                       && prepared.clip == cull.view_projection && prepared.mask == cull.pvs_mask
                       && prepared.culling_off == cull.camera_culling_off;
    }

    // Fresh visibility starts with every group visible and no counts.
    if (!reuse_camera) {
        m_camera_culling[index] = {};
        m_colour_visible[index].assign(m_groups[index].size(), true);
    }

    cull.reuse_camera = reuse_camera;
    cull.gpu_view.planes = cull.planes;
    stats::gauge("gpu driven mesh", cull.gpu ? 1 : 0);
    cull.gpu_view.plane_count = cull.camera_culling_off ? 0u : 6u;
    cull.gpu_view.pvs = cull.pvs_mask;
    cull.gpu_view.use_pvs = cull.use_pvs;
}

// Tests group `i` of `cull`'s layer against the camera and the PVS and counts what survives.
void LevelScene::cull_group(LayerCulling& cull, std::size_t i) {
    const auto index = static_cast<std::size_t>(cull.layer);
    auto& group = m_groups[index][i];
    auto& camera_counts = m_camera_culling[index];

    const bool visible = !group.bounded || (cull.layer == Layer::Mobys && cull.camera_culling_off)
                         || !group_outside(cull, group);

    m_colour_visible[index][i] = visible;
    group.gpu_camera = group.gpu_pvs = {};

    // On the GPU path the group is culled per instance by the GPU, or sent nowhere.
    if (cull.gpu) {
        cull_group_on_gpu(cull, group, visible);
        return;
    }

    update_pvs_survivors(cull, group);
    cull.pvs_rejected += group.count - group.pvs_count;
    camera_counts.candidates += group.count;

    // A group outside the camera is counted as culled.
    if (!visible) {
        camera_counts.rejected += group.count;
        return;
    }

    // With camera culling off, the PVS survivors are what is drawn.
    if (cull.camera_culling_off) {
        camera_counts.submitted += group.pvs_count;
        camera_counts.rejected += group.count - group.pvs_count;
        return;
    }

    update_camera_survivors(cull, group);
    camera_counts.submitted += group.camera_count;
    camera_counts.rejected += group.count - group.camera_count;

    // Count the instances that have no bounds, which the camera test cannot cull.
    for (const auto& bounds : group.caster_bounds) {
        camera_counts.unbounded += !bounds.valid;
    }
}

// Whether `group`'s bounds lie wholly outside `cull`'s camera: all six planes in an inspection
// view, the four sides otherwise.
bool LevelScene::group_outside(const LayerCulling& cull, const DrawGroup& group) const {
    return cull.inspection ? outside(cull.planes, group.low, group.high)
                           : outside(cull.sides, group.low, group.high);
}

// Counts `group` on the GPU path: one outside the camera is culled and sent nowhere; a visible
// one is culled per instance by the GPU, its counts upper bounds.
void LevelScene::cull_group_on_gpu(LayerCulling& cull, DrawGroup& group, bool visible) {
    auto& camera_counts = m_camera_culling[static_cast<std::size_t>(cull.layer)];

    // On the GPU path, a group outside the camera is counted as culled and sent nowhere.
    if (!visible) {
        camera_counts.candidates += group.count;
        camera_counts.rejected += group.count;
        group.pvs_count = group.count;
        group.camera_count = 0;
        return;
    }

    group.gpu_camera = gpu_batch(group, cull.gpu_view);
    group.pvs_count = group.camera_count = group.count;
    camera_counts.candidates += group.count;
    camera_counts.submitted += group.count;  // candidate upper bound; GPU counts are asynchronous
    group.camera_valid = group.pvs_valid = false;
}

// On the CPU path, keeps `group`'s PVS survivors current: without the PVS every instance survives
// it; else the survivors are rebuilt when the mask changed.
void LevelScene::update_pvs_survivors(const LayerCulling& cull, DrawGroup& group) {
    const bool stale = !group.pvs_valid || group.pvs_mask != cull.pvs_mask;

    // Without the PVS, a new mask makes the camera list stale too.
    if (!cull.use_pvs) {
        // A new mask makes the camera list stale too.
        if (stale) {
            group.camera_valid = false;
        }

        group.pvs_count = group.count;
        group.pvs_mask = cull.pvs_mask;
        group.pvs_valid = true;
        return;
    }

    // A current list is kept.
    if (!stale) {
        return;
    }

    m_pvs_survivors.clear();

    // UI instances (moby_light alpha above 1.5) and the ones the mask shows survive.
    for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
        // The PVS leaves a UI instance in, and keeps an instance whose zone the mask shows.
        if (group.cpu_instances[n].moby_light[3] > 1.5f
            || Pvs::visible(cull.pvs_mask, group.occlusion[n])) {
            m_pvs_survivors.push_back(group.cpu_instances[n]);
        }
    }

    group.pvs_count = static_cast<int>(m_pvs_survivors.size());
    fill_compact_group(
        group, group.pvs_count, {group.pvs_inputs, group.pvs_instances}, m_pvs_survivors
    );
    group.pvs_mask = cull.pvs_mask;
    group.pvs_valid = true;
    group.camera_valid = false;
}

// Rebuilds `group`'s camera survivors when the clip matrix or the PVS list changed: each instance
// outside the PVS or the camera is dropped; UI instances always stay.
void LevelScene::update_camera_survivors(const LayerCulling& cull, DrawGroup& group) {
    // A current list is kept.
    if (group.camera_valid && group.camera_clip == cull.view_projection) {
        return;
    }

    m_camera_survivors.clear();

    // Each instance outside the PVS or the camera is dropped; UI instances always stay.
    for (std::size_t n = 0; n < group.cpu_instances.size(); ++n) {
        const auto& bounds = group.caster_bounds[n];
        const bool ui = group.cpu_instances[n].moby_light[3] > 1.5f;

        // An instance the PVS hides is dropped.
        if (cull.use_pvs && !ui && !Pvs::visible(cull.pvs_mask, group.occlusion[n])) {
            continue;
        }

        // An instance with bounds wholly outside the camera is dropped.
        if (bounds.valid && !ui && outside(cull.planes, bounds.low, bounds.high)) {
            continue;
        }

        m_camera_survivors.push_back(group.cpu_instances[n]);
    }

    group.camera_count = static_cast<int>(m_camera_survivors.size());
    fill_compact_group(
        group, group.camera_count, {group.camera_inputs, group.camera_instances}, m_camera_survivors
    );
    group.camera_clip = cull.view_projection;
    group.camera_valid = true;
}

// Writes `survivors`, `count` of `group`'s instances, into its compact vertex array and buffer
// `compact`, made the first time and reused after; none is needed when all or none survive.
void LevelScene::fill_compact_group(
    const DrawGroup& group,
    int count,
    CompactBuffers compact,
    const std::vector<InstanceData>& survivors
) {
    // A compact buffer is needed only when some instances survive and some do not.
    if (!count || count == group.count) {
        return;
    }

    // The compact inputs and buffer are made the first time and reused after.
    if (compact.inputs.id() == 0) {
        DrawGroup made = make_group(group.model);

        compact.inputs = std::move(made.inputs);
        compact.instances = std::move(made.instances);
    }

    compact.instances.write(renderer::gpu::bytes_of(survivors), renderer::gpu::Usage::Stream);
}

// Prepares a culled layer's colour, declares its reads and draws it, in its own pass when it
// has one.
void LevelScene::draw_culled_layer(const LayerDrawPass& pass, const LayerCulling& cull) {
    const Layer layer = pass.layer;
    renderer::RenderState& state = pass.state;

    const bool prepared_colour =
        !state.depth_prepass
        && (prepares_scenery_colour(layer)
            || (pass.world_view && !pass.own_colour_pass && prepares_moby_colour(layer)));
    const LayerColourDraw colour{
        layer,
        pass.input,
        state,
        cull.gpu_view,
        cull.inspection,
        pass.colour_batch,
        !cull.pvs_off && (!m_pvs.grid.empty() || m_pvs.game),
        cull.pvs_rejected,
        pass.world_view
    };
    const auto layer_colour =
        prepared_colour ? prepare_colour_timed(colour) : PreparedLayerColour{};
    const auto draw = [&] {
        std::optional<stats::Scope> timing;

        // Time raster work inside its own pass.
        if (pass.own_colour_pass) {
            timing.emplace(layer_name(layer), stats::kGpu);
        }

        draw_visible_layer(colour, prepared_colour ? &layer_colour : nullptr);
    };

    // The enclosing prepass owns the attachments. Declare reads after culling chooses the streams.
    if (state.depth_prepass) {
        const auto reads = renderer::raster_reads(
            "depth prepass mesh inputs",
            classic_colour_inputs(layer, state, cull.gpu_view, cull.inspection)
        );

        // A layer whose reads cannot be declared cannot draw in the prepass.
        if (!reads) {
            throw std::runtime_error(reads.error().message);
        }
    }

    // Enhanced world buckets and the depth prepass already have an enclosing pass.
    if (!pass.own_colour_pass || prepared_colour) {
        draw();
        return;
    }

    const auto inputs = classic_colour_inputs(layer, state, cull.gpu_view, cull.inspection);

    // Standalone layer draws preserve the original blend and material order.
    renderer::raster_pass(
        pass.pass_name.empty() ? layer_name(layer) : pass.pass_name,
        state.target,
        inputs,
        std::cref(draw)
    );
}

// Prepares a layer's colour, the mobys' timed on their own.
PreparedLayerColour LevelScene::prepare_colour_timed(const LayerColourDraw& draw) {
    std::optional<stats::Scope> timing;

    // The mobys' colour preparation is timed on its own.
    if (draw.layer == Layer::Mobys) {
        timing.emplace("mobys prepare colour");
    }

    return prepare_layer_colour(draw);
}

}  // namespace openrac::scene
