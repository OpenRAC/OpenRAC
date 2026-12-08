// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Heat haze patches over the picture (haze.cpp).

#pragma once

#include <array>
#include <span>

#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"
#include "renderer/math.h"

namespace openrac::renderer {

// Heat haze over the picture (mod interface 1.12, openrac_api.haze_set): each patch a ball in the
// world whose picture behind it wobbles. Drawn before the HUD on the render worker.
class Haze {
public:
    Haze() = default;
    // Frees its GL objects; the context must be current.
    ~Haze();
    // Owns GL objects: neither copied nor moved.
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
    // Frees its GL objects and forgets any failure. The context must be current.
    void release();

private:
    // Builds the shader on first use and sizes the copy to `output`; false, and off for the rest
    // of the run, when either fails.
    bool prepare(const FrameBuffer& output);
    // Binds `output` and the draw's state, shader and copy.
    void bind_state(const FrameBuffer& output);
    // Draws a quad per patch on the screen, `m` the view projection, `height` the target's.
    void draw_patches(
        const Mat4& m, std::span<const std::array<float, 5>> patches, float seconds, int height
    );

    FrameBuffer m_copy;     // The picture as drawn, read through the patches.
    Shader m_shader;        // The haze program (haze.vert, haze.frag).
    unsigned m_vao = 0;     // The empty vertex array the patches draw with.
    bool m_failed = false;  // True once the shader or the copy failed: off until release().
};

}  // namespace openrac::renderer
