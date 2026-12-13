// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The motion blur's passes (motion_blur.h): velocity extraction, the jump flood that spreads the
// strongest nearby velocity, and the gather that blurs the colour along it.

#include "enhanced/fsr3/motion_blur.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced/fsr3/temporal_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"

namespace openrac::enhanced::fsr3_detail {
using namespace openrac::gl;

namespace {
// Fullscreen passes bind texture units explicitly, independent of previous scene state.
void bind(unsigned unit, unsigned texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
}
}  // namespace

std::optional<renderer::Vec3> reference_displacement(
    const renderer::Camera& current, const renderer::Camera& previous
) {
    // The tracking blur needs the same target in both frames.
    if (!current.target || !previous.target || !current.target_id
        || current.target_id != previous.target_id) {
        return std::nullopt;
    }

    renderer::Vec3 delta{};
    float distance_squared = 0;

    // The target's movement since the last frame, per axis.
    for (std::size_t i = 0; i < delta.size(); ++i) {
        delta[i] = (*current.target)[i] - (*previous.target)[i];

        // A non-finite position gives no displacement.
        if (!std::isfinite(delta[i])) {
            return std::nullopt;
        }

        distance_squared += delta[i] * delta[i];
    }

    // Match the velocity pass's teleport rejection; never smear a target jump across the scene.
    return distance_squared < 64.f ? std::optional{delta} : std::nullopt;
}

bool MotionBlur::apply(const BlurFrame& frame) {
    // Failed resources and disabled exposure leave the unblurred presentation path active.
    if (m_failed || !std::isfinite(frame.strength) || frame.strength <= 0) {
        return false;
    }

    const float intensity =
        std::clamp(frame.strength, 0.f, 1.f)
        * (frame.camera_relative ? std::clamp(frame.tuning.cutscene_multiplier, 0.f, 2.f) : 1.f);

    // A zero cutscene multiplier suppresses blur without changing gameplay tuning.
    if (intensity <= 0) {
        return false;
    }

    const Passes passes{
        frame,
        intensity,
        std::clamp(frame.tuning.max_radius, 1, 128),
        std::clamp(frame.tuning.samples, 8, 64),
        std::clamp(frame.tuning.min_motion, .1f, 4.f)
    };
    const stats::Scope timing(
        frame.camera_relative ? "Camera motion blur" : "Target-relative motion blur", stats::kGpu
    );
    crash::breadcrumb("motion blur");
    const auto& display = frame.display;

    const auto [rw, rh] = frame.render_size;
    std::string error;

    // Never record passes against incomplete or invalid render targets.
    if (rw <= 0 || rh <= 0
        || !prepare({display.width, display.height}, {rw, rh}, frame.tuning.quality, error)) {
        log::warn("Motion blur disabled: {}", error);
        m_failed = true;
        glBindFramebuffer(GL_FRAMEBUFFER, display.framebuffer);
        glViewport(0, 0, display.width, display.height);
        return false;
    }

    begin_passes();

    // Direct FSR output already owns a separate input; only the reference needs a snapshot.
    if (!frame.reconstructed_colour) {
        copy_colour(display);
    }

    extract_velocity(passes);
    const int source = jump_flood(passes);

    gather(passes, source);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);

    return true;
}

void MotionBlur::extract_velocity(const Passes& passes) {
    const auto& frame = passes.frame;
    const auto& display = frame.display;

    const auto [rw, rh] = frame.render_size;
    const auto& inverse_raster = frame.inverse_raster;
    const auto& previous_view = frame.previous_view;
    const auto& camera_position = frame.camera_position;
    const auto& reference_delta = frame.reference_delta;
    const auto& jitter = frame.jitter;
    const auto motion = frame.motion;
    const auto depth = frame.depth;
    const auto max_radius = passes.max_radius;
    const auto min_motion = passes.min_motion;
    const auto camera_relative = frame.camera_relative;
    const auto intensity = passes.intensity;
    const auto milliseconds = frame.milliseconds;

    const stats::Scope extract_scope("Motion blur velocity", stats::kGpu);
    const auto& extract = m_extract_variants[camera_relative ? 1 : 0];

    extract.use();
    bind(0, motion);
    bind(1, depth);
    glUniform1i(extract.uniform("motion_texture"), 0);
    glUniform1f(extract.uniform("max_radius"), float(max_radius));
    glUniform1f(extract.uniform("min_motion"), min_motion);
    glUniform1i(extract.uniform("camera_relative"), camera_relative ? 1 : 0);
    glUniform1i(extract.uniform("depth_texture"), 1);
    glUniformMatrix4fv(extract.uniform("inverse_raster"), 1, GL_FALSE, inverse_raster.data());
    glUniformMatrix4fv(extract.uniform("previous_view"), 1, GL_FALSE, previous_view.data());
    glUniform3f(
        extract.uniform("camera_position"),
        camera_position[0],
        camera_position[1],
        camera_position[2]
    );
    glUniform3f(
        extract.uniform("reference_delta"),
        reference_delta[0],
        reference_delta[1],
        reference_delta[2]
    );
    glUniform2f(extract.uniform("jitter"), jitter[0], jitter[1]);
    glUniform2f(extract.uniform("display_size"), float(display.width), float(display.height));
    // Strength 1 is a 1/60 s exposure; normalize displayed-frame displacement by its duration.
    glUniform1f(extract.uniform("exposure"), intensity * 16.666667f / std::max(milliseconds, 1.f));
    glBindFramebuffer(GL_FRAMEBUFFER, m_velocity.framebuffer());
    glViewport(0, 0, rw, rh);
    let_go_colour();
    const std::array inputs{motion, depth};

    // Extraction initializes complete exposure-scaled velocity and depth before seed propagation.
    raster_pass("blur velocity", {m_velocity.framebuffer()}, inputs, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
}

void MotionBlur::begin_passes() const {
    glBindVertexArray(m_vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

int MotionBlur::first_jump(const Passes& passes) const {
    const auto& display = passes.frame.display;

    const auto [rw, rh] = passes.frame.render_size;
    const auto max_radius = passes.max_radius;

    const int radius = std::max(
        int(std::ceil(float(max_radius) * float(rw) / float(display.width))),
        int(std::ceil(float(max_radius) * float(rh) / float(display.height)))
    );
    // The flood steps in seed cells, which are m_seed_scale render pixels wide.
    const int cells = (radius + m_seed_scale - 1) / m_seed_scale;
    int jump = 1;

    // The first jump is the smallest power of two that covers the blur radius in seed cells.
    while (jump < cells) {
        jump *= 2;
    }

    return jump;
}

renderer::Shader& MotionBlur::next_jump(bool fast, bool unique) {
    // Unique seeds have their own flood.
    if (unique) {
        return m_unique_jump;
    }

    return fast ? m_fast_jump : m_jump;
}

void MotionBlur::set_flood_uniforms(const renderer::Shader& program, const FloodSetup& setup) {
    glUniform1i(program.uniform("seed_texture"), 0);
    glUniform1i(program.uniform("velocity_texture"), 1);
    glUniform1f(program.uniform("min_motion"), setup.min_motion);
    glUniform1f(program.uniform("side_spread"), setup.spread);
    glUniform2f(program.uniform("display_size"), float(setup.display[0]), float(setup.display[1]));
    glUniform1i(program.uniform("seed_scale"), setup.seed_scale);
}

void MotionBlur::flood_pass(const renderer::Shader& program, int source, int jump, bool first) {
    bind(0, m_seeds[source].texture());
    glUniform1i(program.uniform("jump_pixels"), jump);
    glBindFramebuffer(GL_FRAMEBUFFER, m_seeds[1 - source].framebuffer());
    let_go_colour();
    // The initial shader reads only seed dimensions, not undefined seed pixels.
    const std::array inputs{m_velocity.texture(), m_seeds[source].texture()};
    const auto sampled = std::span(inputs).first(first ? 1u : 2u);

    raster_pass("blur seed propagation", {m_seeds[1 - source].framebuffer()}, sampled, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
}

void MotionBlur::set_seed_viewport(std::array<int, 2> render_size) const {
    const auto [rw, rh] = render_size;

    // Seed targets are the render size divided by m_seed_scale, rounded up.
    glViewport(
        0, 0, (rw + m_seed_scale - 1) / m_seed_scale, (rh + m_seed_scale - 1) / m_seed_scale
    );
}

MotionBlur::FloodSetup MotionBlur::flood_setup(
    const Passes& passes, int jump, bool fast, bool unique
) const {
    const auto& display = passes.frame.display;

    return {
        {display.width, display.height},
        passes.min_motion,
        std::clamp(passes.frame.tuning.spread, 0.f, 1.f),
        jump,
        m_seed_scale,
        fast,
        unique
    };
}

int MotionBlur::run_flood(
    std::array<renderer::Shader*, 2> programs,
    int jump,
    const std::function<void(const renderer::Shader&, int)>& set_up,
    int& pass_count
) {
    int source = 0;

    // Halve the jump each pass until it reaches one cell.
    for (; jump >= 1; jump /= 2) {
        const stats::Scope flood("Motion blur jump flood", stats::kGpu);
        auto& program = pass_count == 0 ? *programs[0] : *programs[1];

        program.use();
        set_up(program, pass_count);
        flood_pass(program, source, jump, pass_count == 0);
        source = 1 - source;
        ++pass_count;
    }

    return source;
}

int MotionBlur::jump_flood(const Passes& passes) {
    // Adapted from SphynxMotionBlurToolkit's jfp_simple: keep the source coordinate,
    // follow its velocity footprint, and propagate through eight neighbours at shrinking jumps.
    // Full render-resolution seeds preserve thin objects before any dilation can discard them.
    // Each R32UI packs two exact 16-bit coordinates; the initial flood generates them implicitly.
    const int jump = first_jump(passes);

    bind(1, m_velocity.texture());
    const bool fast = renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurFastPath);
    auto& first = fast ? m_fast_first_jump : m_first_jump;

    const bool unique =
        fast && m_unique_jump.id()
        && renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurUniqueSeeds);
    auto& next = next_jump(fast, unique);

    const bool reuse =
        renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurSetupReuse);
    const FloodSetup setup = flood_setup(passes, jump, fast, unique);
    const bool refresh = !m_flood_setup || *m_flood_setup != setup;
    int setups = 0;

    const auto uniforms = [&](const renderer::Shader& program) {
        set_flood_uniforms(program, setup);
        ++setups;
    };

    // Without program reuse, both programs get their uniforms once before the passes.
    if (!reuse) {
        // Set the uniforms on both flood programs.
        for (auto* program : {&first, &next}) {
            program->use();
            uniforms(*program);
        }
    }

    set_seed_viewport(passes.frame.render_size);
    int pass_count = 0;

    const int source = run_flood(
        {&first, &next},
        jump,
        [&](const renderer::Shader& program, int pass) {
            // With reuse, the first two passes set uniforms, one for each program, when they
            // changed.
            if (reuse && refresh && pass < 2) {
                uniforms(program);
            }
        },
        pass_count
    );

    stats::gauge("motion blur JFA passes", pass_count);
    stats::gauge("motion blur JFA uniform setups", setups);
    stats::gauge("motion blur unique seeds", unique ? 1 : 0);
    m_flood_setup = setup;

    return source;
}

void MotionBlur::gather(const Passes& passes, int source) {
    const auto& frame = passes.frame;
    const auto& display = frame.display;
    const auto reconstructed_colour = frame.reconstructed_colour;
    const auto samples = passes.samples;
    const auto min_motion = passes.min_motion;
    const auto& tuning = frame.tuning;
    const auto& jitter = frame.jitter;

    const stats::Scope gather("Motion blur gather", stats::kGpu);
    auto& resolve = reconstructed_colour ? m_copy_resolve : m_resolve;

    resolve.use();
    bind(0, reconstructed_colour ? reconstructed_colour : m_colour.texture());
    bind(1, m_velocity.texture());
    bind(2, m_seeds[source].texture());
    glUniform1i(resolve.uniform("colour_texture"), 0);
    glUniform1i(resolve.uniform("sample_count"), samples);
    glUniform1i(
        resolve.uniform("adaptive_samples"),
        renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurAdaptiveSamples) ? 1 : 0
    );
    glUniform1f(resolve.uniform("min_motion"), min_motion);
    glUniform1f(
        resolve.uniform("depth_tolerance"), std::clamp(tuning.depth_tolerance, .001f, .05f)
    );
    glUniform1i(resolve.uniform("velocity_texture"), 1);
    glUniform1i(resolve.uniform("seed_texture"), 2);
    glUniform1i(resolve.uniform("seed_scale"), m_seed_scale);
    glUniform2f(resolve.uniform("jitter"), jitter[0], jitter[1]);
    glBindFramebuffer(GL_FRAMEBUFFER, display.framebuffer);
    glViewport(0, 0, display.width, display.height);

    // The copying gather writes every pixel of the display; the other keeps those that hold still.
    if (reconstructed_colour && display.framebuffer != 0) {
        let_go_colour();
    }

    const std::array inputs{
        reconstructed_colour ? reconstructed_colour : m_colour.texture(),
        m_velocity.texture(),
        m_seeds[source].texture()
    };
    // Only COPY_UNCHANGED covers stationary pixels; the other gather must retain the displayed
    // reconstruction.
    const vkgl::TemporalTarget target{
        display.framebuffer,
        reconstructed_colour ? vkgl::TemporalContents::Overwrite : vkgl::TemporalContents::Preserve,
        renderer::graph::Aspect::Colour,
        false,
        vkgl::TemporalConsumer::Attachment
    };
    raster_pass("blur gather", target, inputs, [] { glDrawArrays(GL_TRIANGLES, 0, 3); });
}

void let_go_colour() {
    // Only where the backend can let an attachment go (the Vulkan backend, OpenGL ES).
    if (glInvalidateFramebuffer != nullptr
        && renderer::render_opt::enabled(renderer::render_opt::Opt::OverwriteDiscard)) {
        const GLenum colour = GL_COLOR_ATTACHMENT0;

        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colour);
    }
}

}  // namespace openrac::enhanced::fsr3_detail
