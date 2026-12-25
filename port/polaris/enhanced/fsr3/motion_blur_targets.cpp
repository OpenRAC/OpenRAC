// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Motion blur shader preparation and render-target ownership.

#include "common/log.h"
#include "common/stats.h"
#include "fsr3_shaders.h"
#include "polaris/backends/vulkan/passes/native_compute.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/enhanced/fsr3/motion_blur.h"
#include "polaris/enhanced/fsr3/temporal_pass.h"
#include "polaris/gpu/target.h"

namespace openrac::enhanced::fsr3_detail {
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

        // The seeds hold packed coordinates at the seed scale.
        if (!m_velocity.create(rw, rh, renderer::gpu::Format::Rgba16Float, 0, error)
            || !m_seeds[0].create(sw, sh, renderer::gpu::Format::R32Whole, 0, error)
            || !m_seeds[1].create(sw, sh, renderer::gpu::Format::R32Whole, 0, error)) {
            return false;
        }

        m_size = {width, height, rw, rh};
        m_seed_scale = scale;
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
    if (!m_colour.create(width, height, renderer::gpu::Format::Rgba8, 0, error)) {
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
    if (!m_colour.let_compute_write()) {
        return 0;
    }

    return m_colour.texture();
}

void MotionBlur::present_reconstruction(const renderer::RenderTarget& display) {
    // The native complete-image blit retains its existing filtering and extent.
    blit_pass(
        "blur reconstruction presentation",
        m_colour.framebuffer(),
        display.framebuffer,
        vk::TemporalConsumer::Attachment,
        [this, display] {
            const renderer::gpu::Rect whole{.width = display.width, .height = display.height};

            renderer::gpu::copy({m_colour.framebuffer(), display.framebuffer, whole, whole});
        }
    );
    renderer::gpu::set_target(display);
}

void MotionBlur::copy_colour(const renderer::RenderTarget& display) {
    const stats::Scope copy("Motion blur colour copy", stats::kGpu);

    // The native complete-image blit retains its existing filtering and extent.
    blit_pass(
        "blur display snapshot",
        display.framebuffer,
        m_colour.framebuffer(),
        vk::TemporalConsumer::Shader,
        [this, display] {
            const renderer::gpu::Rect whole{.width = display.width, .height = display.height};

            renderer::gpu::copy({display.framebuffer, m_colour.framebuffer(), whole, whole});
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

    m_size = {};
    m_flood_setup.reset();
    m_failed = false;
}
}  // namespace openrac::enhanced::fsr3_detail
