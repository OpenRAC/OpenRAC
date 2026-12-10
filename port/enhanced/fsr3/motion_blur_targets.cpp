// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Motion blur shader preparation and render-target ownership.

#include "common/log.h"
#include "common/stats.h"
#include "enhanced/fsr3/motion_blur.h"
#include "enhanced/fsr3/temporal_pass.h"
#include "fsr3_shaders.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/passes/native_compute.h"

namespace openrac::enhanced::fsr3_detail {
using namespace openrac::gl;

bool MotionBlur::prepare(
    std::array<int, 2> display, std::array<int, 2> render, bool quality, std::string& error
) {
    const auto [width, height] = display;
    const auto [rw, rh] = render;

    // The colour target comes first; the rest of the blur uses its size.
    if (!prepare_colour(width, height, error)) {
        return false;
    }

    // The shaders are built once; the last extract variant is built last, so it marks the set as
    // done.
    if (!m_extract_variants.back().id() && !build_programs(error)) {
        return false;
    }

    // Performance (the default) searches trails on a half-resolution grid.
    const int scale =
        !quality && renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurHalfFlood)
            ? 2
            : 1;

    // The velocity and seed targets are made again when a size or the seed scale changes.
    if (m_size != std::array{width, height, rw, rh} || m_seed_scale != scale) {
        m_size = {};
        const int sw = (rw + scale - 1) / scale;
        const int sh = (rh + scale - 1) / scale;

        // Velocity is RG16F (0x881A); seeds are RG32UI (0x8236) at the seed scale.
        if (!m_velocity.create(rw, rh, 0x881A, 0, error)
            || !m_seeds[0].create(sw, sh, 0x8236, 0, error)
            || !m_seeds[1].create(sw, sh, 0x8236, 0, error)) {
            return false;
        }

        m_size = {width, height, rw, rh};
        m_seed_scale = scale;
    }

    // Fullscreen passes draw with an empty vertex array, made once.
    if (!m_vao) {
        glGenVertexArrays(1, &m_vao);
    }

    return true;
}

bool MotionBlur::build_velocity_programs(std::string& error) {
    // One velocity extraction per mode: target-relative gameplay blur and camera-relative blur.
    for (unsigned mode = 0; mode < m_extract_variants.size(); ++mode) {
        auto velocity_source = renderer::shader_constants(
            shaders::blur_velocity_frag, {{"camera_relative", int(mode)}}
        );
        velocity_source.insert(
            velocity_source.find('\n') + 1,
            mode ? "#define OPENRAC_BLUR_CAMERA 1\n" : "#define OPENRAC_BLUR_GAMEPLAY 1\n"
        );

        // A velocity variant that fails to build fails the blur.
        if (!m_extract_variants[mode].build(
                mode ? "camera blur velocity" : "target blur velocity",
                shaders::fullscreen_vert,
                velocity_source,
                error
            )) {
            return false;
        }
    }

    return true;
}

bool MotionBlur::build_programs(std::string& error) {
    std::string copy_resolve(shaders::blur_resolve_frag);

    copy_resolve.insert(copy_resolve.find('\n') + 1, "#define COPY_UNCHANGED 1\n");
    std::string fast_jump(shaders::blur_jump_frag);

    fast_jump.insert(fast_jump.find('\n') + 1, "#define FAST_FLOOD 1\n");
    std::string fast_first(fast_jump);
    std::string unique_jump(fast_jump);

    unique_jump.insert(unique_jump.find('\n') + 1, "#define UNIQUE_SEEDS 1\n");
    fast_first.insert(fast_first.find('\n') + 1, "#define INITIALIZE_SEEDS 1\n");
    std::string first_jump(shaders::blur_jump_frag);

    first_jump.insert(first_jump.find('\n') + 1, "#define INITIALIZE_SEEDS 1\n");

    // Every flood and resolve program is needed; one failing build fails the blur.
    if (!m_fast_first_jump
             .build("blur fast initial flood", shaders::fullscreen_vert, fast_first, error)
        || !m_fast_jump.build("blur fast flood", shaders::fullscreen_vert, fast_jump, error)
        || !m_first_jump
                .build("blur initial jump flood", shaders::fullscreen_vert, first_jump, error)
        || !m_jump
                .build("blur jump flood", shaders::fullscreen_vert, shaders::blur_jump_frag, error)
        || !m_resolve.build(
            "relative blur resolve", shaders::fullscreen_vert, shaders::blur_resolve_frag, error
        )
        || !m_copy_resolve
                .build("blur and copy resolve", shaders::fullscreen_vert, copy_resolve, error)) {
        return false;
    }

    // A velocity variant that fails to build fails the blur.
    if (!build_velocity_programs(error)) {
        return false;
    }

    // The unique-seed flood is optional; without it the original flood is used.
    if (!m_unique_jump.build("blur unique flood", shaders::fullscreen_vert, unique_jump, error)) {
        log::warn("Original motion-blur flood retained: {}", error);
        error.clear();
    }

    return true;
}

bool MotionBlur::prepare_colour(int width, int height, std::string& error) {
    // The colour target is kept while its size holds.
    if (m_colour_size == std::array{width, height}) {
        return true;
    }

    m_colour_size = {};

    // A failed creation leaves the size cleared, so the next call tries again.
    if (!m_colour.create(width, height, GL_RGBA8, 0, error)) {
        return false;
    }

    m_colour_size = {width, height};

    return true;
}

unsigned MotionBlur::reconstruction_output(int width, int height) {
    // After a failure the blur offers no output.
    if (m_failed) {
        return 0;
    }

    std::string error;

    // The reconstruction writes into the blur's colour target.
    if (!prepare_colour(width, height, error)) {
        return 0;
    }

    // The upscaler writes the target from compute, so it needs storage, which is allocated once.
    if (!vkgl::storage_texture(m_colour.texture())
        && !vkgl::allocate_storage_texture(m_colour.texture(), GL_RGBA8, width, height)) {
        return 0;
    }

    return m_colour.texture();
}

void MotionBlur::present_reconstruction(const renderer::RenderTarget& display) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_colour.framebuffer());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, display.framebuffer);
    // The native complete-image blit retains its existing filtering and extent.
    blit_pass(
        "blur reconstruction presentation",
        m_colour.framebuffer(),
        display.framebuffer,
        vkgl::TemporalConsumer::Attachment,
        [width = display.width, height = display.height] {
            glBlitFramebuffer(
                0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST
            );
        }
    );
    glBindFramebuffer(GL_FRAMEBUFFER, display.framebuffer);
    glViewport(0, 0, display.width, display.height);
}

void MotionBlur::copy_colour(const renderer::RenderTarget& display) {
    const stats::Scope copy("Motion blur colour copy", stats::kGpu);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, display.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_colour.framebuffer());
    // The native complete-image blit retains its existing filtering and extent.
    blit_pass(
        "blur display snapshot",
        display.framebuffer,
        m_colour.framebuffer(),
        vkgl::TemporalConsumer::Shader,
        [width = display.width, height = display.height] {
            glBlitFramebuffer(
                0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST
            );
        }
    );
}

void MotionBlur::release() {
    m_velocity.release();

    // Release both seed targets.
    for (auto& seeds : m_seeds) {
        seeds.release();
    }

    m_colour.release();

    // Release every velocity variant.
    for (auto& shader : m_extract_variants) {
        shader.release();
    }

    m_fast_first_jump.release();
    m_fast_jump.release();
    m_unique_jump.release();
    m_first_jump.release();
    m_jump.release();
    m_resolve.release();
    m_copy_resolve.release();
    m_colour_size = {};

    // The vertex array exists only after the first prepare.
    if (m_vao) {
        glDeleteVertexArrays(1, &m_vao);
    }

    m_vao = 0;
    m_size = {};
    m_flood_setup.reset();
    m_failed = false;
}
}  // namespace openrac::enhanced::fsr3_detail
