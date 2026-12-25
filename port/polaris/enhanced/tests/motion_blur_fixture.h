// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Synthetic colour/depth/motion inputs shared by the blur regression scenarios.

#pragma once

#include <array>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/enhanced/fsr3/motion_blur.h"

namespace openrac::test::motion_blur {
// Small square fixtures keep exact full-frame comparisons inexpensive.
inline constexpr int kSize = 64;
// An RGBA8 image.
using Pixels = std::vector<std::array<unsigned char, 4>>;
// Reference frames are collected first, then checked against the direct output path.
extern std::vector<Pixels> reference_frames;
// Number of reference frames checked so far.
extern std::size_t compared_frames;
// True to check frames against the references instead of recording them.
extern bool compare_direct;
// Records or compares the complete output, including untouched pixels and alpha.
void compare_pixels(const Pixels& result);

// Owns synthetic input targets and the production blur pipeline for one scenario.
struct Fixture {
    renderer::FrameBuffer output;  // Output target.
    // Motion and depth inputs.
    enhanced::fsr3_detail::FrameTarget motion, depth;
    enhanced::fsr3_detail::MotionBlur blur;  // The blur under test.
    // Input colour.
    Pixels colour = Pixels(kSize * kSize, {0, 0, 255, 255});
    // Motion vector per pixel.
    std::vector<std::array<float, 4>> vectors = std::vector<std::array<float, 4>>(kSize * kSize);
    // Depth per pixel.
    std::vector<std::array<float, 4>> depths =
        std::vector<std::array<float, 4>>(kSize * kSize, {.5f, 0, 0, 0});
    renderer::Mat4 previous = renderer::identity();        // Previous view.
    renderer::Mat4 inverse_raster = renderer::identity();  // Raster to world transform.
    renderer::Vec3 reference_delta{};                      // Tracking focus movement.
    bool camera_relative = false;                          // True for cutscene blur.
    renderer::MotionBlurSettings tuning;                   // Blur settings.
    // Raster jitter.
    std::array<float, 2> jitter{};

    // Allocates colour, motion and depth targets in the test context.
    bool create(std::string& error);
    // Adds a foreground red square with eight pixels of horizontal motion.
    void moving_square(bool reject = false);
    // Uploads inputs and captures the production result for complete-frame comparison.
    Pixels render(float strength = 1.f, float ms = 16.666667f);
    // Releases blur resources before the enclosing GL context is destroyed.
    ~Fixture();
};
}  // namespace openrac::test::motion_blur
