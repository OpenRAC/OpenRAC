// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GTAO pass (gtao.h): its shader variants, its targets and its passes.

#include "enhanced/renderer/gtao.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced/renderer/shader_recipe_sources.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "renderer/renderer.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gl_world.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
using namespace openrac::gl;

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

        // The vertex array is made once.
        if (!m_vao) {
            glGenVertexArrays(1, &m_vao);
        }
    }

    return true;
}

bool Gtao::prepare(int width, int height, int scale, bool visibility, bool copy_depth) {
    // GTAO needs enhanced rendering and compute.
    if (!enhanced_rendering_available() || m_failed || !glDispatchCompute || !glMemoryBarrier) {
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
        GLint limit = 0;

        glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &limit);
        const std::size_t cells = std::size_t(ao_width) * ao_height;

        // The AO buffer must fit the device's texture buffer.
        if (cells > std::size_t(limit)) {
            return false;
        }

        // The buffer and its texture view are made once.
        if (!m_ao_buffer) {
            glGenBuffers(1, &m_ao_buffer);
            glGenTextures(1, &m_ao_texture);
        }

        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_ao_buffer);
        glBufferData(GL_SHADER_STORAGE_BUFFER, cells * 4, nullptr, GL_DYNAMIC_DRAW);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(world::gl::GL_TEXTURE_BUFFER, m_ao_texture);
        glTexBuffer(world::gl::GL_TEXTURE_BUFFER, GL_RGBA8, m_ao_buffer);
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
    if (!enhanced_rendering_available()) {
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
        glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
        glViewport(0, 0, target.width, target.height);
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
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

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

    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, destination);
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
    }
}

void Gtao::bind_inputs(const RenderTarget& target) const {
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glBindVertexArray(m_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_sampled_depth);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, target.normal_texture);
    glActiveTexture(GL_TEXTURE0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, m_ao_buffer);
}

void Gtao::restore_state(const RenderTarget& target) {
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(world::gl::GL_TEXTURE_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Gtao::release() {
    m_sampled_depth = 0;
    m_hi_z.release();
    m_depth.release();

    // Release the AO view.
    if (m_ao_texture) {
        glDeleteTextures(1, &m_ao_texture);
    }

    // Release the AO buffer.
    if (m_ao_buffer) {
        glDeleteBuffers(1, &m_ao_buffer);
    }

    m_ao_texture = m_ao_buffer = 0;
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

    // Release the vertex array.
    if (m_vao != 0) {
        glDeleteVertexArrays(1, &m_vao);
    }

    m_vao = 0;
    m_failed = false;
}
}  // namespace openrac::renderer
