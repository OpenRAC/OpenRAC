// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's depth blur, drawn over the world from the frame's depth (photo_dof.cpp).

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
    PhotoDof() = default;
    // Frees its GL objects; the context must be current.
    ~PhotoDof();
    // Owns GL objects: neither copied nor moved.
    PhotoDof(const PhotoDof&) = delete;
    PhotoDof& operator=(const PhotoDof&) = delete;
    PhotoDof(PhotoDof&&) = delete;
    PhotoDof& operator=(PhotoDof&&) = delete;
    // Blurs `output` in place by each pixel's distance from the focus. `amount` 0 to 1 sizes the
    // widest blur; `range` is the sharp part's depth as a share of the focus distance; `focus` the
    // focus point in texture units; `seconds` the frame's time, for the focus pull.
    void apply(
        FrameBuffer& output,
        const Mat4& projection,
        float amount,
        float range,
        std::array<float, 2> focus,
        float seconds
    );
    // Frees its GL objects and forgets the focus and any failure. The context must be current.
    void release();

private:
    // Builds the shaders and sizes the targets to `output`; false, and off until release(), when
    // one fails.
    bool prepare(const FrameBuffer& output);
    // Sets the passes' GL state and vertex array.
    void bind_state();
    // Moves the focus distance toward the focus point's depth in `output` (`lens` the
    // projection's depth terms, `texel` a pixel's size), into the other focus target.
    void pull_focus(
        const FrameBuffer& output,
        const std::array<float, 4>& lens,
        std::array<float, 2> focus,
        std::array<float, 2> texel,
        float seconds
    );
    // Blurs `output` by each pixel's distance from the focus just pulled.
    void blur(
        FrameBuffer& output,
        const std::array<float, 4>& lens,
        std::array<float, 2> texel,
        float amount,
        float range
    );

    FrameBuffer m_copy;                  // The picture as drawn, read by the blur.
    FrameBuffer m_out;                   // The blurred picture, before it goes back.
    std::array<FrameBuffer, 2> m_focus;  // The focus pull, read from one and written to the other.
    int m_focus_now = 0;                 // Index of the m_focus buffer last written.
    bool m_focus_known = false;          // False until a frame has set the focus distance.
    Shader m_focus_shader;               // Moves the focus distance toward the focus point's.
    Shader m_shader;                     // The blur itself.
    unsigned m_vao = 0;                  // The empty vertex array the passes draw with.
    bool m_failed = false;               // True after a failure; off until release().
};

}  // namespace openrac::renderer
