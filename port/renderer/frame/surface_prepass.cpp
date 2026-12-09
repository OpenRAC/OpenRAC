// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Renderer depth/normal prepass recording and its Vulkan graph boundary, before depth reuse and
// GTAO.
#include <stdexcept>

#include "common/breadcrumbs.h"
#include "common/stats.h"
#include "renderer/frame/colour_graph_backend.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer/settings/render_opt.h"

namespace openrac::renderer {
void Renderer::draw_surface_prepass(const FrameInput& input, RenderState& state, bool normals) {
    using namespace gl;
    glDepthMask(GL_TRUE);
    glClearDepth(0);

    // Alpha zero marks background or unusable authored normals.
    if (normals) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    } else {
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }

    state.depth_prepass = true;
    glColorMask(normals, normals, normals, normals);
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
#if defined(OPENRAC_VULKAN)
    // The depth-only path writes directly into the world target.
    if (gl::is_vulkan()) {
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

        return;
    }
#endif
    record();
}

// Produces reusable depth, normals and AO before any world-colour pass samples them.
void Renderer::prepare_world_lighting(
    const FrameInput& input, const RenderTarget& target, RenderState& state, const FramePlan& plan
) {
    using namespace gl;
    const bool early_lighting = plan.early_lighting;
    const bool indirect_ao = plan.gtao && plan.needs_indirect_ao;

    run_world_prepass(input, target, state, early_lighting || plan.gtao);
    const auto& surface = state.surface_lighting;

    // Indirect AO runs on the prepass; its depth then serves the passes after it.
    if (indirect_ao) {
        run_indirect_ao(input, state, early_lighting);
    }

    // Probe selection needs world depth when a hook or the early lighting asks for it.
    if (input.after_world_depth || early_lighting) {
        select_probe_depth(input, target, state);
    }

    // Early lighting needs depth.
    if (surface.depth && early_lighting) {
        draw_early_lighting(input, state);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glDepthMask(GL_TRUE);

    // The profiling probe throws the prepass depth away, so world colour draws its own.
    if (plan.discard_prepass) {
        glClearDepth(0);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        state.reuse_prepass_depth = false;
    }

    stats::gauge("world depth reused", state.reuse_prepass_depth ? 1 : 0);
}

void Renderer::run_world_prepass(
    const FrameInput& input, const RenderTarget& target, RenderState& state, bool normals
) {
    using namespace gl;
    crash::breadcrumb("world depth prepass");
    // Early background/UI and sky have already drawn. Depth now belongs
    // exclusively to the world and remains intact through its colour passes.
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    const bool surface_prepass = normals && begin_surface_prepass(state);

    render_surface_prepass(input, state, surface_prepass);

    // Reuse the prepass depth without overwriting previously drawn sky or background.
    if (surface_prepass) {
        finish_surface_prepass(target);
    }

    glClearColor(
        input.clear_colour[0], input.clear_colour[1], input.clear_colour[2], input.clear_colour[3]
    );
    state.reuse_prepass_depth = true;
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    auto& surface = state.surface_lighting;

    surface.normals = state.target.normal_texture;
    surface.depth =
        surface_prepass && m_surface_prepass.samples() == 1 ? state.target.depth_texture : 0;

    // The known selector only samples depth. A depth-only prepass already wrote the
    // world attachment when that target exposes it as a single-sample texture.
    if (!surface_prepass && input.prepares_world_depth && is_vulkan()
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
    using namespace gl;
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
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_selection_depth.id());
        glBlitFramebuffer(
            0,
            0,
            target.width,
            target.height,
            0,
            0,
            target.width,
            target.height,
            GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT,
            GL_NEAREST
        );
        surface.depth = m_selection_depth.depth_texture();
    }

    // The hook gets the depth only when there is one.
    if (surface.depth && input.after_world_depth) {
        input.after_world_depth({surface.depth, target.width, target.height});
    }
}

void Renderer::draw_early_lighting(const FrameInput& input, RenderState& state) {
    crash::breadcrumb("early lighting");

    // Each enabled renderer that asks for early lighting draws it.
    for (const auto& r : m_renderers) {
        // Disabled renderers and ones that need no early lighting are skipped.
        if (r->enabled && r->needs_early_lighting(input)) {
            r->render_early_lighting(state.surface_lighting, input, state);
        }
    }
}
}  // namespace openrac::renderer
