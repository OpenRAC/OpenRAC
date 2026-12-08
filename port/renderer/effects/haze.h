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
    // Frees its GL objects; the context must be current.
    ~Haze();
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
    FrameBuffer m_copy;     // The picture as drawn, read through the patches.
    Shader m_shader;        // The haze program (haze.vert, haze.frag).
    unsigned m_vao = 0;     // The empty vertex array the patches draw with.
    bool m_failed = false;  // True once the shader or the copy failed: off until release().
};

}  // namespace openrac::renderer
