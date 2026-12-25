// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Everything that draws depend on, as one value. The backend keeps two: what the renderers asked
// for, and what the context was last told. Before a draw it sets only what differs.

#pragma once

#include <array>
#include <optional>

#include "polaris/gpu/draw.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/slots.h"

namespace openrac::renderer::gpu::opengl {

// How many texel places there are. OpenGL has one row of places for both kinds, and a program may
// not read two kinds from one place, so the texel places follow the texture places.
inline constexpr unsigned kTexelSlots = 8;

// One place more, for textures that are being written.
inline constexpr unsigned kEditSlot = kTextureSlots + kTexelSlots;

// Where draws go and how they are put there.
struct Output {
    unsigned framebuffer = 0;
    Rect area{};
    std::optional<Rect> inside{};
    DrawState draw{};
    Stencil stencil = Stencil::Unused;
    bool depth_clamp = false;
    bool precise_depth = false;
    bool wireframe = false;

    bool operator==(const Output&) const = default;
};

// What draws read.
struct Input {
    unsigned program = 0;
    unsigned vertices = 0;                           // A vertex array's name.
    std::array<unsigned, kEditSlot> textures{};      // The texture places, then the texel places.
    std::array<unsigned, kTextureSlots> samplers{};  // How; 0 reads a texture its own way.

    bool operator==(const Input&) const = default;
};

}  // namespace openrac::renderer::gpu::opengl
