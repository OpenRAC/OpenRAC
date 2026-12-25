// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's hidden mobys: which effects go with them. An effect goes when its maker is hidden,
// or, when the game does not say who made it, when it sits on a hidden moby.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "polaris/core/renderer.h"

namespace openrac::frontend {

// The mobys a photo leaves out: their addresses, and the room each takes in the world.
struct HiddenMobys {
    std::vector<std::uint32_t> addresses;       // Sorted.
    std::vector<std::array<float, 4>> spheres;  // Centre and radius, game units.
    std::vector<std::uint32_t> live;            // Every moby of the frame, sorted.

    // Whether the moby at `address` is hidden; 0 names none.
    [[nodiscard]] bool has(std::uint32_t address) const;

    // Whether `address` is a moby of the frame. An owner that is not one tells nothing.
    [[nodiscard]] bool knows(std::uint32_t address) const;
};

// Whether `quad` belongs to one of `hidden`.
bool hides_quad(const HiddenMobys& hidden, const renderer::EffectQuad& quad);

// Whether `strip`, whose vertices are `vertices`, belongs to one of `hidden`.
bool hides_strip(
    const HiddenMobys& hidden,
    const renderer::EffectStrip& strip,
    std::span<const renderer::EffectVertex> vertices
);

// Draws `quad` at no size. It stays in the list, as later quads count on the textures it uploads.
void collapse_quad(renderer::EffectQuad& quad);

// Draws a strip's `vertices` at no size.
void collapse_strip(std::span<renderer::EffectVertex> vertices);

}  // namespace openrac::frontend
