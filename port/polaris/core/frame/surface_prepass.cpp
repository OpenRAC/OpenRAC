// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Renderer depth/normal prepass recording and its Vulkan graph boundary, before depth reuse and
// GTAO.
#include <stdexcept>

#include "common/breadcrumbs.h"
#include "common/stats.h"
#include "polaris/core/frame/colour_graph_backend.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/target.h"

namespace openrac::renderer {
void Renderer::draw_surface_prepass(const FrameInput& input, RenderState& state, bool normals) {
    gpu::Clear values{.depth = 0.0f, .stencil = true};

    // Alpha zero marks background or unusable authored normals.
    if (normals) {
        values.colour.emplace();
    }

    gpu::clear(values);

    state.depth_prepass = true;
    state.prepass_normals = normals;
    const stats::Scope depth("world depth prepass", stats::kGpu);

    // The same enabled scene layers feed graph and reference prepasses.
    for (const auto& renderer : m_renderers) {
        // Disabled layers must remain absent from depth and normal coverage too.
        if (renderer->enabled) {
            renderer->render_depth(input, state);
        }
    }

    state.depth_prepass = false;
}

void Renderer::render_surface_prepass(const FrameInput& input, RenderState& state, bool normals) {
    const auto record = [this, &input, &state, normals] {
        draw_surface_prepass(input, state, normals);
    };

    // It sees what the last pass wrote without being told.
    if (!gpu::limits().ordered_passes) {
        record();
        return;
    }

    // The depth-only path writes directly into the world target.
    const auto result = backend::record_surface_prepass(
        normals ? m_surface_prepass.id() : state.target.framebuffer,
        normals,
        normals && m_surface_prepass.samples() > 1,
        record
    );

    // Fail the frame if its depth producer could not record.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// Produces reusable depth, normals and AO before any world-colour pass samples them.
void Renderer::prepare_world_lighting(
    const FrameInput& input, const RenderTarget& target, RenderState& state, const FramePlan& plan
) {
    const bool early_lighting = plan.early_lighting;
    const bool indirect_ao = plan.gtao && plan.needs_indirect_ao;

    run_world_prepass(input, target, state, early_lighting || plan.gtao);
    const auto& surface = state.surface_lighting;

    // Indirect AO runs on the prepass; its depth then serves the passes after it.
    if (indirect_ao) {
        run_indirect_ao(input, state, early_lighting);
    }

    // Probe selection needs world depth when a pass or the early lighting asks for it.
    if (input.passes.light_selection.run || early_lighting) {
        select_probe_depth(input, target, state);
    }

    // Early lighting needs depth.
    if (surface.depth && early_lighting) {
        draw_early_lighting(input, state);
    }

    gpu::set_target(target);

    // The profiling probe throws the prepass depth away, so world colour draws its own.
    if (plan.discard_prepass) {
        gpu::clear({.depth = 0.0f, .stencil = true});
        state.reuse_prepass_depth = false;
    }

    stats::gauge("world depth reused", state.reuse_prepass_depth ? 1 : 0);
}

void Renderer::run_world_prepass(
    const FrameInput& input, const RenderTarget& target, RenderState& state, bool normals
) {
    crash::breadcrumb("world depth prepass");
    // Early background/UI and sky have already drawn. Depth now belongs
    // exclusively to the world and remains intact through its colour passes.
    gpu::set_target(target);
    const bool surface_prepass = normals && begin_surface_prepass(state);

    render_surface_prepass(input, state, surface_prepass);

    // Reuse the prepass depth without overwriting previously drawn sky or background.
    if (surface_prepass) {
        finish_surface_prepass(target);
    }

    state.reuse_prepass_depth = true;
    auto& surface = state.surface_lighting;

    surface.normals = state.target.normal_texture;
    surface.depth =
        surface_prepass && m_surface_prepass.samples() == 1 ? state.target.depth_texture : 0;

    // The known selector only samples depth. A depth-only prepass already wrote the
    // world attachment when that target exposes it as a single-sample texture.
    if (!surface_prepass && input.passes.light_selection.prepares
        && render_opt::enabled(render_opt::Opt::ProbeSelectionDirectDepth)) {
        surface.depth = target.depth_texture;
    }
}

void Renderer::run_indirect_ao(const FrameInput& input, RenderState& state, bool early_lighting) {
    auto& surface = state.surface_lighting;

    // Nothing changes when AO draws nothing.
    if (!m_ambient_occlusion->render(input, state.target, false, early_lighting)) {
        return;
    }

    // Early lighting reads the raw visibility at AO's own scale; otherwise the full-size
    // visibility is kept.
    if (early_lighting) {
        surface.raw_ambient_visibility = m_ambient_occlusion->raw_texture();
        surface.ao_scale = input.gtao_settings.half_resolution ? 2 : 1;
        surface.ao_strength = input.gtao_settings.strength;
    } else {
        surface.ambient_visibility = m_ambient_occlusion->visibility_texture();
    }

    state.stats.draw_calls += early_lighting ? 0 : 1;
    state.stats.triangles += early_lighting ? 0 : 1;
    surface.depth = m_ambient_occlusion->depth_texture();
}

void Renderer::select_probe_depth(
    const FrameInput& input, const RenderTarget& target, RenderState& state
) {
    auto& surface = state.surface_lighting;

    crash::breadcrumb("probe coverage selection");
    const stats::Scope selection("probe coverage selection", stats::kGpu);
    std::string error;

    // Without depth from the prepass or AO, the frame's depth is copied into a single-sample
    // target of the frame's size.
    if (!surface.depth
        && ((m_selection_depth.width() == target.width
             && m_selection_depth.height() == target.height)
            || m_selection_depth.create(target.width, target.height, error, 1, true))) {
        const gpu::Rect whole{.width = target.width, .height = target.height};

        gpu::copy(
            {.from = target.framebuffer,
             .to = m_selection_depth.id(),
             .source = whole,
             .place = whole,
             .pictures = gpu::kDepth | gpu::kStencil}
        );
        surface.depth = m_selection_depth.depth_texture();
    }

    // The pass gets the depth only when there is one.
    if (surface.depth && input.passes.light_selection.run) {
        input.passes.light_selection.run({surface.depth, target.width, target.height});
    }
}

void Renderer::draw_early_lighting(const FrameInput& input, RenderState& state) {
    crash::breadcrumb("early lighting");

    // Each enabled renderer that asks for early lighting draws it.
    for (const auto& r : m_renderers) {
        SurfaceRenderer* surface = r->surface();

        // Disabled renderers and ones that need no early lighting are skipped.
        if (r->enabled && surface != nullptr && surface->needs_early_lighting(input)) {
            surface->render_early_lighting(state.surface_lighting, input, state);
        }
    }
}
}  // namespace openrac::renderer
