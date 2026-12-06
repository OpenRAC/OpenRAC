// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
#pragma once

#include <array>

#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"
#include "renderer/math.h"

namespace openrac::renderer {

// Photo mode's depth blur: the world blurred by its distance from the focus point, as a camera
// lens does. Drawn over the world and under the HUD on the render worker. It reads the frame's
// depth, so the frame must have a depth texture (one sample a pixel) while it is on.
class PhotoDof {
public:
    ~PhotoDof();
    // `amount` 0 to 1 sizes the widest blur; `range` is the sharp part's depth as a share of the
    // focus distance; `focus` the focus point in texture units; `seconds` the frame's time, for
    // the focus pull.
    void apply(
        FrameBuffer& output,
        const Mat4& projection,
        float amount,
        float range,
        std::array<float, 2> focus,
        float seconds
    );
    void release();

private:
    FrameBuffer m_copy;
    FrameBuffer m_out;                   // The blurred picture, before it goes back.
    std::array<FrameBuffer, 2> m_focus;  // The focus pull, read from one and written to the other.
    int m_focus_now = 0;
    bool m_focus_known = false;
    Shader m_focus_shader;
    Shader m_shader;
    unsigned m_vao = 0;
    bool m_failed = false;
};

}  // namespace openrac::renderer
