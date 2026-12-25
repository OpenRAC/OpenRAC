// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where the draws that record() callbacks make go: the framebuffer, the part of it, and what is
// done with its pictures as a whole.

#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "polaris/gpu/rect.h"

namespace openrac::renderer {
struct RenderTarget;
}  // namespace openrac::renderer

namespace openrac::renderer::gpu {

// The pictures of a framebuffer, one bit each.
inline constexpr std::uint8_t kColour = 1;
inline constexpr std::uint8_t kDepth = 2;
inline constexpr std::uint8_t kStencil = 4;

// Sends the draws that follow into all of `target`.
void set_target(const RenderTarget& target);

// Sends them into the part `area` of `framebuffer`, 0 for the window. A shape that reaches out of
// the part is still drawn there, unless keep_inside() says no.
void set_target(unsigned framebuffer, const Rect& area);

// Sends them into another framebuffer, in the same part.
void set_framebuffer(unsigned framebuffer);

// Sends them into another part of the same framebuffer.
void set_area(const Rect& area);

// Keeps what is drawn and cleared inside `area`; without one, nothing is cut. set_target() ends it.
void keep_inside(const std::optional<Rect>& area);

// The framebuffer drawn into, and the part of it.
[[nodiscard]] unsigned target_framebuffer();
[[nodiscard]] Rect target_area();

// How many samples a pixel of `framebuffer` has; 1 without anti-aliasing.
[[nodiscard]] int samples_of(unsigned framebuffer);

// Makes the depth picture `texture` that of `framebuffer`, or takes it away where 0.
void attach_depth(unsigned framebuffer, unsigned texture);

// What clear() fills. What has no value stays as it is.
struct Clear {
    std::optional<std::array<float, 4>> colour{};  // Red first.
    std::optional<float> depth{};                  // Reversed depth is farthest at 0.
    bool stencil = false;                          // Whether the stencil becomes 0.
};

// Fills the framebuffer drawn into, all of it or what keep_inside() leaves.
void clear(const Clear& values);

// Lets go of the `pictures` of `framebuffer`: nobody reads them again before they are cleared or
// drawn over whole. A phone's GPU then never writes them to memory.
void drop(unsigned framebuffer, std::uint8_t pictures);

// A copy between framebuffers. The areas count from the bottom left.
struct Copy {
    unsigned from = 0;
    unsigned to = 0;
    Rect source{};
    Rect place{};                     // The size of `source`, unless the copy is stretched.
    std::uint8_t pictures = kColour;  // Depth and stencil only at the same size.
    bool smooth = false;              // Whether a stretched colour is blended between pixels.
};

// Copies pictures from one framebuffer to another. Several samples a pixel become one where the
// other framebuffer has one. What is drawn into and kept inside stays as it was set.
void copy(const Copy& what);

}  // namespace openrac::renderer::gpu
