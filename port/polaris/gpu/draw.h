// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A draw as plain data, and the pass that carries a list of them out.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "polaris/gpu/blend.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/compare.h"
#include "polaris/gpu/program.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/texture.h"
#include "polaris/gpu/topology.h"

namespace openrac::renderer {
struct RenderTarget;
}  // namespace openrac::renderer

namespace openrac::renderer::gpu {

// What a draw does with the target's stencil, a small count kept for each pixel.
enum class Stencil : std::uint8_t {
    Unused,
    // Counts the closed volumes a pixel's surface is in: where the depth test fails, a face turned
    // away adds one and a face turned to the camera takes one off.
    CountVolumes,
    // Draws only where the count is not 0.
    WhereCounted,
};

// Everything one draw depends on. Nothing else changes it and it leaves nothing set behind it.
// What it points at must live until draw_pass() returns.
struct Draw {
    const Program* program = nullptr;
    std::span<const std::byte> constants{};  // The program's constants struct (constants_of).
    std::span<const unsigned> textures{};    // Read by tex_T0, tex_T1 and so on; 0 for none.
    std::span<const Sampler> samplers{};     // How; a texture without one is read its own way.
    Blend blend = kReplace;
    float blend_constant = 0.0f;           // The alpha of the constant blend factors.
    std::uint8_t channels = kAllChannels;  // The channels written.
    Topology topology = Topology::Triangles;
    Geometry geometry{};
    unsigned first = 0;               // The first vertex, or the first index.
    unsigned count = 3;               // How many vertices, or indices.
    int base_vertex = 0;              // Added to every index.
    Compare depth = Compare::Always;  // Tested against the target's depth.
    bool depth_write = false;         // Whether the target's depth becomes the draw's.
    Stencil stencil = Stencil::Unused;
    std::optional<Rect> scissor{};  // Nothing is drawn outside it.
};

// The bytes of a constants struct, for Draw::constants.
template <typename Constants>
[[nodiscard]] std::span<const std::byte> constants_of(const Constants& constants) {
    return std::as_bytes(std::span(&constants, 1));
}

// What a pass does with the picture its target already holds.
enum class Contents : std::uint8_t {
    Keep,     // It is drawn over.
    Replace,  // The draws cover every pixel, so it need not be read.
};

// Where the draws of one pass go.
struct PassDesc {
    std::string_view name;               // Names the pass in captures and timings.
    const RenderTarget& target;          // The framebuffer drawn into.
    Contents contents = Contents::Keep;  // What becomes of its picture.
    std::optional<Rect> viewport{};      // The part drawn into; all of it without one.
    std::optional<Rect> stencil_area{};  // The part whose stencil starts the pass at 0.
};

// Draws `draws` in order into the pass's target. The textures they read become the pass's inputs.
// Throws std::runtime_error when the pass cannot be recorded, as raster_pass() does.
void draw_pass(const PassDesc& pass, std::span<const Draw> draws);

// Fills the colour of `target` with `colour`, red first, and its depth with `depth` if given.
void clear(
    const RenderTarget& target,
    const std::array<float, 4>& colour,
    std::optional<float> depth = std::nullopt
);

}  // namespace openrac::renderer::gpu
