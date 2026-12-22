// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fsr3 frame resolve: velocities, particle reactivity, SDK dispatch and displayed-pose history.

#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "common/stats.h"
#include "enhanced/fsr3/fsr3_internal.h"
#include "enhanced/fsr3/temporal_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/vkgl.h"
#include "scene/level_renderer.h"

namespace openrac::enhanced {
using namespace openrac::gl;

void Fsr3::State::build_velocities() {
    const stats::Scope timing("FSR velocity setup");

    velocities.clear();

    // Map by stable identity, never by draw order; disappearing objects cannot shift another object's history.
    for (const auto& instance : instances) {
        // Blended mobys have no opaque depth and belong in the reactive colour difference.
        if (instance.blend || instance.lighting_only
            || !scene->motion_instance_visible(instance, view.raster)) {
            continue;
        }

        const auto old = previous.find(instance.temporal_id);
        bool matched = !dispatch.reset && instance.temporal_id != 0 && old != nullptr;

        matched = matched && old->model == instance.model;

        // A replaced skeleton or a large translation must not reproject an unrelated pose.
        if (matched) {
            float movement = 0;

            // The fourth matrix column contains the world translation.
            for (std::size_t n = 12; n < 15; ++n) {
                const float delta = instance.matrix[n] - old->matrix[n];

                movement += delta * delta;
            }

            matched = movement < 64 && (instance.palette < 0) == (old->palette < 0);
        }

        const auto& from = matched ? *old : instance;
        scene::MotionInstance velocity;

        velocity.model = instance.model;
        velocity.current = instance.matrix;
        velocity.previous = from.matrix;
        velocity.palettes = {instance.palette, from.palette};
        velocity.alpha = instance.tint[3];
        velocity.floats_on_water = instance.floats_on_water && scene->deformation_active();
        // Simulation-driven offsets have no previous field snapshot: reject stale object history.
        velocity.reactive = !matched || velocity.floats_on_water
                            || from.floats_on_water != velocity.floats_on_water;
        velocity.exclude_glow =
            std::abs(instance.moby_light[3]) > .5f && instance.moby_ambient[3] > .5f;

        // Camera motion already reprojects the depth of unchanged rigid objects.
        // Keep the object draw when it needs to reject history or has a different pose.
        if (!velocity.reactive && instance.palette < 0 && velocity.current == velocity.previous) {
            continue;
        }
        velocities.push_back(velocity);
    }
}

void Fsr3::State::save_palette() {
    const stats::Scope timing("FSR palette history", stats::kGpu);

    previous_palette.update(palette);
}

void Fsr3::State::capture_opaque(const renderer::RenderTarget& target) {
    const stats::Scope timing("FSR opaque copy", stats::kGpu);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, opaque.framebuffer());
    // The callback retains the original complete pre-particle colour snapshot on the render thread.
    fsr3_detail::blit_pass(
        "temporal opaque snapshot",
        target.framebuffer,
        opaque.framebuffer(),
        vkgl::TemporalConsumer::Shader,
        [width = target.width, height = target.height] {
            glBlitFramebuffer(
                0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST
            );
        }
    );
    has_opaque = true;
}

void Fsr3::State::draw_camera_motion(const renderer::RenderTarget& world_target) {
    const stats::Scope timing("FSR camera motion", stats::kGpu);

    // Fullscreen passes use no mesh input, depth test, blending or stencil mask.
    if (!vao) {
        glGenVertexArrays(1, &vao);
    }

    glBindVertexArray(vao);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, world_target.width, world_target.height);
    camera_motion.use();
    glUniformMatrix4fv(camera_motion.uniform("inverse_raster"), 1, GL_FALSE, inverse_raster.data());
    glUniformMatrix4fv(camera_motion.uniform("previous_view"), 1, GL_FALSE, view.previous.data());
    glUniformMatrix4fv(camera_motion.uniform("previous_clip"), 1, GL_FALSE, previous_clip.data());
    glUniform3f(
        camera_motion.uniform("camera_position"),
        camera.position[0],
        camera.position[1],
        camera.position[2]
    );
    glUniform2f(camera_motion.uniform("jitter"), dispatch.jitter[0], dispatch.jitter[1]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, world_target.depth_texture);
    const std::array inputs{world_target.depth_texture};

    // The camera motion pass runs unless the blur-only path skips its inputs.
    if (!plain || !renderer::render_opt::enabled(renderer::render_opt::Opt::BlurOnlySkipInputs)) {
        glBindFramebuffer(GL_FRAMEBUFFER, depth.framebuffer());
        fsr3_detail::let_go_colour();
        glUniform1i(camera_motion.uniform("depth_only"), 1);
        fsr3_detail::raster_pass("temporal float depth", {depth.framebuffer()}, inputs, [] {
            glDrawArrays(GL_TRIANGLES, 0, 3);
        });
    }

    glBindFramebuffer(GL_FRAMEBUFFER, motion.framebuffer());
    fsr3_detail::let_go_colour();
    glUniform1i(camera_motion.uniform("depth_only"), 0);
    // Camera motion initializes both static geometry and sky before object overlays.
    fsr3_detail::raster_pass("temporal camera motion", {motion.framebuffer()}, inputs, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
}

void Fsr3::State::draw_motion(const renderer::RenderTarget& world_target) {
    draw_camera_motion(world_target);

    // Fresh history uses current joints at both endpoints; the reactive flag rejects any old colour.
    if (dispatch.reset || !previous_palette.texture()) {
        save_palette();
    }

    build_velocities();
    view.previous_palette = previous_palette.texture();
    // Attach world depth only after the fullscreen sampling passes have finished.
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, world_target.depth_texture, 0
    );
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    {
        const stats::Scope timing("FSR object motion", stats::kGpu);
        // The reference (fsr-motion-batch off) uses identical pose history, depth and coverage.
        const auto submission =
            renderer::render_opt::enabled(renderer::render_opt::Opt::FsrMotionBatch)
                ? scene::MotionSubmission::Batched
                : scene::MotionSubmission::Individual;
        // Object motion preserves the camera field outside opaque object coverage and only tests
        // world depth.
        const vkgl::TemporalTarget target{
            motion.framebuffer(),
            vkgl::TemporalContents::Preserve,
            renderer::graph::Aspect::Colour,
            true
        };
        fsr3_detail::raster_pass("temporal object motion", target, {}, [this, submission] {
            scene->draw_motion(object_motion, velocities, view, *textures, submission);
        });
    }
    glDisable(GL_DEPTH_TEST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
}

void Fsr3::State::draw_reactive(const renderer::RenderTarget& world_target, unsigned world_colour) {
    const stats::Scope timing("FSR reactive mask", stats::kGpu);

    // A renderer without a particle bucket has no intervening colour changes.
    if (!has_opaque) {
        capture_opaque(world_target);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, reactive.framebuffer());
    fsr3_detail::let_go_colour();
    glBindVertexArray(vao);
    reactive_mask.use();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, world_colour);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, opaque.texture());
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, motion.texture());
    const std::array inputs{world_colour, opaque.texture(), motion.texture()};

    // The mask covers every pixel, including zero reactivity on an unchanged background.
    fsr3_detail::raster_pass("temporal reactive mask", {reactive.framebuffer()}, inputs, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
}

void Fsr3::State::restore_world_depth(
    const renderer::RenderTarget& display_target, unsigned world_depth
) {
    const stats::Scope timing("FSR late world depth", stats::kGpu);

    glBindFramebuffer(GL_FRAMEBUFFER, display_target.framebuffer);
    glViewport(0, 0, display_target.width, display_target.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glDepthMask(GL_TRUE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glBindVertexArray(vao);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, world_depth);
    late_world_depth.use();
    glUniform2f(
        late_world_depth.uniform("display_size"),
        float(display_target.width),
        float(display_target.height)
    );
    glUniform2f(late_world_depth.uniform("jitter"), dispatch.jitter[0], dispatch.jitter[1]);
    const std::array inputs{world_depth};

    // Late overlays need reconstructed full-display depth without overwriting the resolved world
    // colour.
    const vkgl::TemporalTarget target{
        display_target.framebuffer,
        vkgl::TemporalContents::Overwrite,
        renderer::graph::Aspect::Depth,
        false,
        vkgl::TemporalConsumer::Attachment
    };
    fsr3_detail::raster_pass("temporal display depth", target, inputs, [] {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    });
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthFunc(GL_GEQUAL);
    glBindVertexArray(0);
}

bool Fsr3::State::upscale(
    const renderer::RenderTarget& world_target, fsr3_detail::ReconstructionImages images
) {
    std::string error;

    const bool resolved = [&] {
        const stats::Scope upscaler("FSR upscaler", stats::kGpu);

        // Without reconstruction the world is copied to the output as it is.
        if (plain) {
            fsr3_detail::blit_pass(
                "temporal plain presentation",
                world_target.framebuffer,
                display.framebuffer,
                vkgl::TemporalConsumer::Attachment,
                [this] { world.blit_to(display.framebuffer, display.width, display.height); }
            );
            return true;
        }

        crash::breadcrumb("temporal upscaling");
        return dispatch_upscaler(images, error);
    }();

    // A rejected dispatch still presents a complete world and full-resolution HUD, then stops
    // retrying; a failed Arm ASR dispatch instead leaves FSR 3.1 to the next frame.
    if (!resolved) {
        log::error("{}", error);
        fsr3_detail::blit_pass(
            "temporal fallback presentation",
            world_target.framebuffer,
            display.framebuffer,
            vkgl::TemporalConsumer::Attachment,
            [this] { world.blit_to(display.framebuffer, display.width, display.height); }
        );
        failed = !std::exchange(asr_dispatch_failed, false);
    }

    return resolved;
}

void Fsr3::State::apply_blur(
    const renderer::RenderTarget& world_target, const renderer::Vec3& delta, unsigned blur_output
) {
    const bool blurred = blur.apply(
        {display,
         {world_target.width, world_target.height},
         motion.texture(),
         world_target.depth_texture,
         inverse_raster,
         view.previous,
         dispatch.jitter,
         camera.position,
         delta,
         camera_blur,
         blur_strength,
         dispatch.milliseconds,
         blur_settings,
         blur_output}
    );

    // Resource failures still present the complete reconstructed world and HUD.
    if (!blurred && blur_output) {
        blur.present_reconstruction(display);
    }
}

bool Fsr3::State::resolve_images(
    const renderer::RenderTarget& world_target, unsigned world_colour
) {
    const stats::Scope timing("FSR frame resolve");

    draw_motion(world_target);

    // The reactive mask is only for reconstruction.
    if (!plain) {
        draw_reactive(world_target, world_colour);
    }

    // Select the reference before dispatch: only frames that will blur borrow its output.
    const bool blur_frame = !dispatch.reset && !blur_mode_changed && blur_strength > 0
                            && (!camera_blur || blur_settings.cutscene_multiplier > 0);
    std::optional<renderer::Vec3> delta;

    // A camera blur has no reference; other frames that blur take the reference's displacement.
    if (blur_frame) {
        delta = camera_blur ? std::optional{renderer::Vec3{}}
                            : fsr3_detail::reference_displacement(camera, old_camera);
    }

    const unsigned blur_output =
        delta && !plain
                && renderer::render_opt::enabled(renderer::render_opt::Opt::MotionBlurFastPath)
            ? blur.reconstruction_output(display.width, display.height)
            : 0;
    const fsr3_detail::ReconstructionImages images{
        world_colour,
        depth.texture(),
        motion.texture(),
        reactive.texture(),
        blur_output ? blur_output : output_texture
    };
    const bool resolved = upscale(world_target, images);

    // Blur can consume reconstruction only after the synchronous SDK decision succeeds.
    if (resolved && delta) {
        apply_blur(world_target, *delta, blur_output);
    }

    // This known colour-only callback remains before late world effects and native HUD drawing.
    if (finish_colour) {
        finish_colour();
    }

    return resolved;
}

renderer::RenderTarget Fsr3::State::resolve(
    const renderer::RenderTarget& target, unsigned world_colour
) {
    vkgl::set_texture_lod_bias(0.0f);
    bool resolved = false;

    // This synchronous scope finishes all queued draws before displayed-frame history is retained.
    const auto prepare = [this, &resolved, target, world_colour] {
        resolved = resolve_images(target, world_colour);
    };

    // Window-directed copies retain the native acquired-image presentation boundary.
    if (display.framebuffer != 0) {
        const auto result = vkgl::temporal_chain(prepare);

        // Structural failure cannot advance pose, palette or camera history.
        if (!result) {
            throw std::runtime_error(result.error().message);
        }
    } else {
        prepare();
    }

    // Preserve displayed poses (including interpolation), without reallocating survivors.
    const auto changes = previous.update(instances, scene->deformation_active());

    stats::gauge("FSR history nodes inserted", double(changes.inserted));
    stats::gauge("FSR history nodes erased", double(changes.erased));

    save_palette();
    old_camera = camera;
    valid = resolved;
    finish_colour = {};

    return display;
}
}  // namespace openrac::enhanced
