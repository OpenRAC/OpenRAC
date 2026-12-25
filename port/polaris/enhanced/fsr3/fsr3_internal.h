// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private temporal frame state shared by setup and resolve; no frontend includes this file.

#pragma once

#include <chrono>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/enhanced/asr/asr_context.h"
#include "polaris/enhanced/fsr3/frame_target.h"
#include "polaris/enhanced/fsr3/fsr3.h"
#include "polaris/enhanced/fsr3/motion_blur.h"
#include "polaris/enhanced/fsr3/object_history.h"
#include "polaris/enhanced/fsr3/palette_history.h"
#include "polaris/enhanced/fsr3/sdk_context.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/motion.h"

namespace openrac::enhanced {
// Render-thread state, retaining the previous displayed frame rather than a previous simulation tick.
struct Fsr3::State {
    fsr3_detail::MotionBlur blur;                // The motion blur pass.
    float blur_strength = 0;                     // Blur strength of the frame.
    renderer::MotionBlurSettings blur_settings;  // Blur settings of the frame.
    bool camera_blur = false;                    // True for cutscene blur.
    bool blur_mode_changed = false;              // True when the blur mode changed this frame.
    fsr3_detail::SdkContext sdk;                 // AMD pipelines and GPU history.
    asr_detail::AsrContext asr;        // Arm's pipelines and GPU history, on tile-based GPUs.
    bool use_asr = false;              // Whether asr, not sdk, holds the live history.
    bool asr_refused = false;          // ASR could not start on this device; FSR 3.1 stays.
    bool asr_dispatch_failed = false;  // This frame's ASR dispatch failed; FSR 3.1 takes over.
    // No upscaler: the world is copied to the picture unjittered, for motion blur alone (temporal
    // upscaling off) or on Android when ASR cannot run (FSR 3.1 is never used there).
    bool plain_wanted = false;
    bool plain = false;  // True when the plain copy is in use.
    // Returns true when ASR may run on this device.
    [[nodiscard]] bool asr_possible() const;
    renderer::FrameBuffer world;        // Render-resolution colour and sampleable opaque depth.
    fsr3_detail::FrameTarget motion;    // RGBA16F: pixel velocity XY and reactive coverage Z.
    fsr3_detail::FrameTarget depth;     // R32F copy, avoiding depth/stencil view reinterpretation.
    fsr3_detail::FrameTarget reactive;  // R channel, particle and disocclusion reactivity.
    fsr3_detail::FrameTarget opaque;    // World colour before the particle bucket.

    renderer::Shader camera_motion;     // Static world and sky motion, or float depth copy.
    renderer::Shader object_motion;     // Rigid and skinned dynamic velocities.
    renderer::Shader late_world_depth;  // Display-resolution depth for late world effects.
    renderer::Shader reactive_mask;     // Particle colour-difference mask.
    fsr3_detail::PaletteHistory previous_palette;  // Previous displayed joint matrices.
    unsigned output_texture = 0;                   // Display texture last made storage-capable.

    std::vector<scene::Instance> instances;  // Current displayed live mobys.
    std::vector<renderer::Mat4> palette;     // Current displayed joints, padded only on upload.
    fsr3_detail::ObjectHistory previous;     // Last displayed live identities.
    std::vector<scene::MotionInstance> velocities;  // Current/previous pairs for the velocity pass.

    renderer::Camera camera;             // Current unjittered camera.
    renderer::Camera old_camera;         // Previous unjittered camera.
    renderer::Mat4 inverse_raster{};     // Current clip-to-world transform.
    renderer::Mat4 previous_clip{};      // Current clip to previous clip, composed in doubles.
    scene::MotionView view;              // Camera matrices and motion target size.
    renderer::RenderTarget display;      // Final target restored before HUD drawing.
    scene::LevelScene* scene = nullptr;  // Frontend-owned scene, borrowed through render().
    renderer::TexturePool* textures = nullptr;  // Renderer-owned pool, same borrow duration.

    fsr3_detail::Dispatch dispatch;  // Jitter, elapsed time, camera and reset flag for AMD.
    std::chrono::steady_clock::time_point last_time{};  // Previous displayed-frame timestamp.
    int level = -1;                                     // Last configured scene identity.
    int jitter_index = 0;     // Advanced once per displayed frame, independent of game ticks.
    bool valid = false;       // Previous camera and object poses belong to a completed frame.
    bool has_opaque = false;  // The current frame reached its preparticle snapshot hook.
    bool failed = false;      // Suppresses repeated SDK failures until resources are released.
    std::function<void()>
        finish_colour;  // Frame-owned colour grading callback, retained through resolve.

    // Builds renderer-owned helper shaders lazily, before recording any temporal frame.
    [[nodiscard]] bool build_shaders(std::string& error);
    // Makes the render-resolution targets at `size`; the history is no longer valid. False with
    // `error` set when one cannot be made.
    [[nodiscard]] bool resize_world(std::array<int, 2> size, std::string& error);
    // Takes the next jitter sample of a `render_width` frame upscaled to `display_width`, or none
    // without an upscaler.
    void next_jitter(int render_width, int display_width);
    // Allocates render intermediates and SDK histories only when dimensions change.
    [[nodiscard]] bool configure(
        renderer::FrameBuffer& output, std::array<int, 2> size, std::string& error
    );
    // Configures Arm ASR where it is preferred and starts, otherwise FSR 3.1.
    [[nodiscard]] bool configure_upscaler(
        std::array<int, 2> size, std::array<int, 2> display_size, std::string& error
    );
    // Records the chosen upscaler over colour, depth, motion, reactive mask and output.
    [[nodiscard]] bool dispatch_upscaler(
        fsr3_detail::ReconstructionImages inputs, std::string& error
    );
    // Applies a new jitter sample and establishes current/previous camera transforms.
    [[nodiscard]] bool prepare_camera(TemporalFrame frame, float sharpness, std::string& error);
    // Installs the render-resolution world target and the synchronous reconstruction callbacks.
    void attach_frame(TemporalFrame frame, std::array<int, 2> size);
    // Selects matching displayed object histories, rejecting new, replaced and teleported objects.
    void build_velocities();
    // Uploads current joints as the next displayed frame's previous palette.
    void save_palette();
    // Captures opaque colour before particles, restoring the target in the caller.
    void capture_opaque(const renderer::RenderTarget& target);
    // Generates static and dynamic velocity, and the float depth image consumed by AMD.
    void draw_motion(const renderer::RenderTarget& target);
    // Fills camera-only velocity and float depth before dynamic objects overwrite visible motion.
    void draw_camera_motion(const renderer::RenderTarget& target);
    // Builds a reactive mask from particle colour differences and new-object coverage.
    void draw_reactive(const renderer::RenderTarget& target, unsigned world_colour);
    // Resolves completed world colour and returns the display target after retaining history.
    renderer::RenderTarget resolve(const renderer::RenderTarget& target, unsigned world_colour);
    // Prepares motion, reconstruction and blur without committing displayed-frame history.
    bool resolve_images(const renderer::RenderTarget& target, unsigned world_colour);
    // Records the synchronous SDK decision and its existing complete-world fallback.
    bool upscale(const renderer::RenderTarget& target, fsr3_detail::ReconstructionImages images);
    // Applies blur to the completed reconstruction, retaining the unblurred fallback on resource failure.
    void apply_blur(
        const renderer::RenderTarget& target, const renderer::Vec3& delta, unsigned blur_output
    );
    // Writes the world depth back into the display target after upscaling.
    void restore_world_depth(const renderer::RenderTarget& target, unsigned world_depth);
};
}  // namespace openrac::enhanced
