// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Heat haze patches over the picture (haze.cpp).

#pragma once

#include <array>
#include <span>

#include "polaris/core/framebuffer.h"
#include "polaris/core/math.h"
#include "polaris/gpu/program.h"

namespace openrac::renderer {

// Heat haze over the picture (mod interface 1.12, openrac_api.haze_set): each patch a ball in the
// world whose picture behind it wobbles. Drawn before the HUD on the render worker.
class Haze {
public:
    Haze() = default;
    // Frees its GPU objects; the context must be current.
    ~Haze();
    // Owns GPU objects: neither copied nor moved.
    Haze(const Haze&) = delete;
    Haze& operator=(const Haze&) = delete;
    Haze(Haze&&) = delete;
    Haze& operator=(Haze&&) = delete;
    // Wobbles the picture in `output` behind each patch. Each patch: its place (x, y, z, the game's
    // units), radius and strength (a part of its size on the screen). `seconds` moves the wobble.
    void apply(
        FrameBuffer& output,
        const Mat4& view_projection,
        std::span<const std::array<float, 5>> patches,
        float seconds
    );
    // Frees its GPU objects and forgets any failure. The context must be current.
    void release();

private:
    // Builds the shader on first use and sizes the copy to `output`; false, and off for the rest
    // of the run, when either fails.
    bool prepare(const FrameBuffer& output);
    // Draws a quad per patch over `output`, `m` the view projection.
    void draw_patches(
        const FrameBuffer& output,
        const Mat4& m,
        std::span<const std::array<float, 5>> patches,
        float seconds
    );

    FrameBuffer m_copy;      // The picture as drawn, read through the patches.
    gpu::Program m_program;  // haze.vert and haze.frag.
    bool m_failed = false;   // True once the shader or the copy failed: off until release().
};

}  // namespace openrac::renderer
