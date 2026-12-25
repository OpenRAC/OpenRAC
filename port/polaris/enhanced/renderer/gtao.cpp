// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GTAO pass (gtao.h): its shader variants, its targets and its passes.

#include "polaris/enhanced/renderer/gtao.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/renderer/shader_recipe_sources.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
bool Gtao::prepare_program(int scale, bool normals, bool performance, bool hi_z) {
    std::string error;

    m_program = unsigned(scale - 1) + (normals ? 2u : 0u);
    // Hi-Z is specialised independently, so the no-Hi-Z shader retains its original sampling cost.
    const unsigned evaluation = m_program + (hi_z ? kProgramVariants : 0u);
    Shader& kernel = performance ? m_evaluate_performance[evaluation] : m_evaluate[evaluation];

    // The variant's programs are built on first use.
    if (!kernel.id() || !m_composite[m_program].id()) {
        auto [evaluate, composite] =
            enhanced::recipe_sources::gtao(scale, normals, performance, hi_z);

        // A failed build turns GTAO off for the session.
        if ((!kernel.id()
             && !kernel.build_compute(
                 performance ? "GTAO performance horizons" : "GTAO horizons", evaluate, error
             ))
            || (!m_composite[m_program].id()
                && !m_composite[m_program]
                        .build("GTAO filter", shaders::gtao_vert, composite, error))) {
            log::error("GTAO: {}", error);
            m_failed = true;
            return false;
        }
    }

    return true;
}

bool Gtao::prepare(int width, int height, int scale, bool visibility, bool copy_depth) {
    // GTAO needs enhanced rendering and compute.
    if (!renderer::enhanced_rendering_available() || m_failed || !renderer::gpu::limits().compute) {
        return false;
    }

    std::string error;

    // Without direct depth, GTAO keeps its own copy at the target's size.
    if (copy_depth && (m_depth.width() != width || m_depth.height() != height)
        && !m_depth.create(width, height, error, 1, true)) {
        log::error("GTAO: {}", error);
        m_failed = true;
        return false;
    }

    const int ao_width = (width + scale - 1) / scale;
    const int ao_height = (height + scale - 1) / scale;

    // A new AO size needs its buffer sized again.
    if (m_ao_width != ao_width || m_ao_height != ao_height) {
        const std::size_t cells = std::size_t(ao_width) * ao_height;

        // The AO buffer must fit the device's texture buffer.
        if (cells > gpu::limits().buffer_texels) {
            return false;
        }

        m_ao.reserve(cells * 4, gpu::Format::Rgba8, gpu::Usage::Stream);
        m_ao_width = ao_width;
        m_ao_height = ao_height;
    }

    // The visibility target follows the target's size when it is needed.
    if (visibility && (m_visibility.width() != width || m_visibility.height() != height)
        && !m_visibility.create(width, height, error)) {
        log::error("GTAO: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

bool Gtao::render(
    const FrameInput& input, const RenderTarget& target, bool apply_to_colour, bool evaluate_only
) {
    m_sampled_depth = 0;

    // GTAO needs enhanced rendering.
    if (!renderer::enhanced_rendering_available()) {
        return false;
    }

    // Both game and viewer use this perspective form, including off-centre
    // projections. Menus and orthographic targets have no world AO.
    const Mat4& p = input.camera.projection;
    const auto& options = input.gtao_settings;
    const int scale = options.half_resolution ? 2 : 1;

    // GTAO needs a perspective camera, a target of at least 2x2 and some strength.
    if (target.width < 2 || target.height < 2 || p[11] != -1.0f || p[0] == 0 || p[5] == 0
        || options.strength <= 0.0f) {
        return false;
    }

    // Sampling an attachment while drawing back into it would be framebuffer
    // feedback. target.depth_texture is the prepass's own depth, never the colour
    // target's attachment, so the colour composite may sample it too (gtao-direct-depth).
    crash::breadcrumb("GTAO");
    const bool direct_depth =
        target.depth_texture != 0
        && (!apply_to_colour || render_opt::enabled(render_opt::Opt::GtaoDirectDepth));
    const auto scratch =
        direct_depth ? SurfaceDepthScratch{}
                     : lease_surface_depth(target.framebuffer, {target.width, target.height});

    // The targets and the variant must be ready.
    if (!prepare(
            target.width,
            target.height,
            scale,
            !apply_to_colour && !evaluate_only,
            !direct_depth && !scratch
        )
        || !prepare_program(
            scale, target.normal_texture != 0, options.quality != GtaoQuality::Quality, options.hi_z
        )) {
        renderer::gpu::set_target(target);
        return false;
    }

    const stats::Scope pass("gtao");

    prepare_depth(target, direct_depth, scratch);
    bind_inputs(target);
    // Restore shared render state even when graph validation or optional pass recording fails.
    const bool rendered = execute(input, target, apply_to_colour, evaluate_only);

    restore_state(target);

    return rendered;
}

void Gtao::prepare_depth(
    const RenderTarget& target, bool direct_depth, const SurfaceDepthScratch& scratch
) {
    // Direct depth is sampled in place; otherwise the scratch copy or the owned copy.
    if (direct_depth) {
        m_sampled_depth = target.depth_texture;
    } else if (scratch) {
        m_sampled_depth = scratch.texture;
    } else {
        m_sampled_depth = m_depth.depth_texture();
    }

    // Without direct depth, the target's depth is copied first.
    if (!direct_depth) {
        copy_depth(target, scratch);
    }
}

void Gtao::copy_depth(const RenderTarget& target, const SurfaceDepthScratch& scratch) {
    const unsigned destination = scratch ? scratch.framebuffer : m_depth.id();

    const stats::Scope depth("GTAO depth copy", stats::kGpu);

    const auto queued = queue_surface_copy(
        target.framebuffer, destination, {target.width, target.height}, SurfaceCopy::DepthStencil
    );

    // A failed resolve must reject the chain before horizon or lighting consumers execute.
    if (!queued) {
        throw std::runtime_error(queued.error().message);
    }

    // Immediate recording retains the exact original copy or sample-zero resolve.
    if (!*queued) {
        const renderer::gpu::Rect whole{.width = target.width, .height = target.height};

        renderer::gpu::copy(
            {.from = target.framebuffer,
             .to = destination,
             .source = whole,
             .place = whole,
             .pictures = renderer::gpu::kDepth | renderer::gpu::kStencil}
        );
    }
}

void Gtao::bind_inputs(const RenderTarget& target) const {
    renderer::gpu::use_texture(0, m_sampled_depth);
    renderer::gpu::use_texture(2, target.normal_texture);
    renderer::gpu::use_storage(11, m_ao);
}

void Gtao::restore_state(const RenderTarget& target) {
    renderer::gpu::use_texels(1, 0);
    renderer::gpu::set_target(target);
    renderer::gpu::use_texture(0, 0);
}

void Gtao::release() {
    m_sampled_depth = 0;
    m_hi_z.release();
    m_depth.release();

    m_ao.release();
    m_ao_width = m_ao_height = 0;
    m_visibility.release();

    // Release both sets of evaluation programs.
    for (auto* programs : {&m_evaluate, &m_evaluate_performance}) {
        // Every scale of the set.
        for (auto& program : *programs) {
            program.release();
        }
    }

    // The filter is shared by both Hi-Z variants and keeps only the scale/normal variants.
    for (auto& program : m_composite) {
        program.release();
    }

    m_failed = false;
}
}  // namespace openrac::renderer
