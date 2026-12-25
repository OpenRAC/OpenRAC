// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Shared readback state for water solver, optical and scrolling-window regressions.

#pragma once
#include <array>
#include <string>
#include <vector>

#include "polaris/core/shader.h"

namespace openrac::test::water {
// One RGBA float cell.
using Cell = std::array<float, 4>;
// The test grid: 16 cells a side.
inline constexpr unsigned kWidth = 16, kCount = kWidth * kWidth;

// The shaders and buffers a water GPU test shares; all borrowed from the test.
struct Context {
    renderer::Shader& compute;           // The water solver.
    renderer::Shader& read;              // Shader that reads a result back.
    std::string& error;                  // Error of the last build.
    std::vector<unsigned char>& pixels;  // Read-back pixels.
    // The water buffers.
    std::array<unsigned, 5>& buffers;
    // Body records.
    const std::array<Cell, 5>& bodies;
    // Read-back texture, and image buffer.
    unsigned texture, image_buffer;
    const char* vertex;  // Vertex shader source for the read-back.
};

// Compare swell, optical shading and smooth/fine normals with independent analytic values.
void check_optics(Context& fixture);
// Check breaking-crest foam and the shared height/velocity differential samples.
void check_foam(Context& fixture);
// Check screen-space depth reconstruction, refraction rejection and single composition.
void check_transmission(Context& fixture);
// Check the actual packed reflection atlas and box-projected spatial blend.
void check_environment(Context& fixture);
// Check toroidal history, adjacent body metadata, seam sampling and lighting receivers.
void check_window(Context& fixture);
// Compare bicubic height reconstruction with an independent periodic CPU reference.
void check_sampling(Context& fixture);
}  // namespace openrac::test::water
