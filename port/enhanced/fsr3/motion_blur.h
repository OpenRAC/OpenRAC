// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Per-pixel motion blur for the FSR3 path: one frame's inputs, and the passes that turn the frame's
// motion vectors into blurred colour.

#pragma once

#include <functional>
#include <optional>

#include "enhanced/fsr3/frame_target.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/settings/motion_blur_settings.h"

namespace openrac::enhanced::fsr3_detail {
// Tracking-focus translation is measured between displayed cameras, independently of the eye.
std::optional<renderer::Vec3> reference_displacement(
    const renderer::Camera& current, const renderer::Camera& previous
);

// Inputs are borrowed by a synchronous blur dispatch; no frame history is retained here.
struct BlurFrame {
    // Display output and render-resolution velocity/depth inputs.
    renderer::RenderTarget display;
    std::array<int, 2> render_size;
    unsigned motion, depth;
    // Current raster-to-world and previous displayed camera transforms.
    const renderer::Mat4& inverse_raster;
    const renderer::Mat4& previous_view;
    // Raster jitter, eye and tracking-focus translation for reference cancellation.
    const std::array<float, 2>& jitter;
    const renderer::Vec3& camera_position;
    const renderer::Vec3& reference_delta;
    // Cutscenes keep original camera motion; strength is normalized by frame duration.
    bool camera_relative;
    float strength, milliseconds;
    // Persistent controls and optional direct upscaler output texture.
    renderer::MotionBlurSettings tuning{};
    unsigned reconstructed_colour = 0;
};

// Target-relative gameplay blur and normal cutscene blur leave FSR input/history unchanged.
class MotionBlur {
public:
    // Optional FSR output: reconstruction writes our colour input without a snapshot copy.
    unsigned reconstruction_output(int width, int height);
    // Presents the complete unblurred result if a later blur pass cannot proceed.
    void present_reconstruction(const renderer::RenderTarget& display);
    // Records velocity extraction, dilation and resolve without reading the output attachment.
    bool apply(const BlurFrame& frame);
    // Releases render-thread resources and clears failure state.
    void release();

private:
    // Validated tuning is shared by the three passes of one synchronous frame.
    struct Passes {
        const BlurFrame& frame;  // The frame being blurred.
        float intensity;         // Blur strength for this frame.
        // Longest trail in pixels, and samples per pixel.
        int max_radius, samples;
        float min_motion;  // Shortest motion that blurs.
    };

    // Preserves display colour only when the upscaler did not write our input directly.
    void copy_colour(const renderer::RenderTarget& display);
    // Produces exposure-scaled velocity and receiver depth for the dilation pass.
    void extract_velocity(const Passes& passes);
    // Sets the state every pass draws with: the empty vertex array, no tests and no blending.
    void begin_passes() const;
    // Returns the first jump of the flood: the smallest power of two that covers the blur radius
    // in seed cells.
    int first_jump(const Passes& passes) const;
    // Returns the flood program of the passes after the first.
    renderer::Shader& next_jump(bool fast, bool unique);
    // Propagates exact source coordinates and returns the final ping-pong target index.
    int jump_flood(const Passes& passes);
    // Resolves moving samples and, for direct reconstruction, copies stationary pixels too.
    void gather(const Passes& passes, int source);
    // Sizes the velocity and seed targets for `display` output from `render` input, the seeds at
    // half resolution unless `quality`. False with `error` set when it fails.
    bool prepare(
        std::array<int, 2> display, std::array<int, 2> render, bool quality, std::string& error
    );
    // Builds the flood, resolve and velocity programs once. False with `error` set when one of the
    // needed ones does not build.
    bool build_programs(std::string& error);
    // Builds the velocity extraction of each mode. False with `error` set when one does not build.
    bool build_velocity_programs(std::string& error);
    // Sizes the colour copy. False with `error` set when it fails.
    bool prepare_colour(int width, int height, std::string& error);
    // Velocity target, and the colour copy.
    FrameTarget m_velocity, m_colour;
    // Size of the colour copy.
    std::array<int, 2> m_colour_size{};
    std::array<FrameTarget, 2>
        m_seeds;  // R32UI packed 16-bit source coordinates, ping-ponged by JFA.
    // Velocity extraction, gameplay and cutscene.
    std::array<renderer::Shader, 2> m_extract_variants;
    // Flood shaders, the resolve, and the resolve that also copies still pixels.
    renderer::Shader m_first_jump, m_jump, m_resolve, m_copy_resolve;
    // Half-resolution flood shaders.
    renderer::Shader m_fast_first_jump, m_fast_jump;
    renderer::Shader m_unique_jump;  // Unique-seed flood; empty when it failed to build.

    // The inputs the flood shaders were last set up with.
    struct FloodSetup {
        // Display size.
        std::array<int, 2> display;
        // Shortest motion, and trail spread.
        float min_motion, spread;
        // First jump distance, and pixels per seed.
        int first_jump, seed_scale;
        // Half-resolution flood, and unique seeds.
        bool fast, unique;
        bool operator==(const FloodSetup&) const = default;
    };

    // Sets the viewport to the seed targets of a `render_size` frame.
    void set_seed_viewport(std::array<int, 2> render_size) const;
    // Returns the flood setup of `passes` with first jump `jump`.
    FloodSetup flood_setup(const Passes& passes, int jump, bool fast, bool unique) const;
    // Runs the flood from `jump` down to one cell: `programs[0]` for the first pass and
    // `programs[1]` for the rest, calling `set_up` with each program and pass number before it
    // draws. Counts the passes in `pass_count` and returns the seed target written last.
    int run_flood(
        std::array<renderer::Shader*, 2> programs,
        int jump,
        const std::function<void(const renderer::Shader&, int)>& set_up,
        int& pass_count
    );
    // Sets the flood uniforms of `setup` on `program`, which is in use.
    static void set_flood_uniforms(const renderer::Shader& program, const FloodSetup& setup);
    // Draws one flood pass of `program` at `jump` from seed target `source` into the other; the
    // `first` pass reads only the velocity.
    void flood_pass(const renderer::Shader& program, int source, int jump, bool first);

    std::optional<FloodSetup> m_flood_setup;  // Last flood setup; unset after a resize.
    unsigned m_vao = 0;                       // Vertex array.
    // Output and render size the targets have.
    std::array<int, 4> m_size{};
    int m_seed_scale = 1;   // Render pixels per seed cell, 2 with motion-blur-half-flood.
    bool m_failed = false;  // True after a failed build, until release.
};

// Lets go of the bound framebuffer's colour, which the next draw overwrites whole, so that a
// tiled GPU does not load it first (overwrite-discard).
void let_go_colour();
}  // namespace openrac::enhanced::fsr3_detail
