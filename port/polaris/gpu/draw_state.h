// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How the draws that record() callbacks make are put into their target. It is set whole, so what a
// draw depends on can be read in one place.

#pragma once

#include <array>
#include <cstdint>

#include "polaris/gpu/blend.h"
#include "polaris/gpu/compare.h"

namespace openrac::renderer::gpu {

// The side of a face that is not drawn. The front is where its corners run counterclockwise.
enum class Cull : std::uint8_t {
    None,
    Back,
    Front,
};

// Everything fixed about the draws that follow.
struct DrawState {
    Blend blend = kReplace;
    std::array<float, 4> blend_constant{};  // The colour of the constant blend factors.
    std::uint8_t channels = kAllChannels;   // The channels written.
    Compare depth = Compare::Always;        // Tested against the target's depth.
    bool depth_write = false;               // Whether the target's depth becomes the draw's.
    Cull cull = Cull::None;

    // Returns whether draws come out the same way.
    bool operator==(const DrawState&) const = default;
};

// Opaque draws: the nearest one stays, reversed depth.
inline constexpr DrawState kOpaque{.depth = Compare::GreaterEqual, .depth_write = true};

// The same for the depth alone, as shadow maps and depth passes are drawn.
inline constexpr DrawState kDepthOnly{
    .channels = 0, .depth = Compare::GreaterEqual, .depth_write = true
};

// Sets how the draws that follow are put into their target.
void set_draw_state(const DrawState& state);

// Makes depths nearer than the near plane count as on it, instead of cutting the shape there.
void set_depth_clamp(bool on);

// Makes the shaders' clip-space depth run from 0 to 1 (precise_depth.h) instead of from -1 to 1.
void set_precise_depth(bool on);

// Draws only the edges of triangles, for the debug overlay.
void set_wireframe(bool on);

}  // namespace openrac::renderer::gpu
