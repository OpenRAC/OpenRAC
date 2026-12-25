// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A picture made on the CPU, drawn over a framebuffer: its RGBA8 pixels are uploaded to a texture
// of its own at each draw and blitted, with nearest filtering, into a rectangle of the target. The
// debug menu's level list (game/common/debug_menu.cpp) is drawn this way: the menu lays out its
// picture, this draws it, so the menu's logic knows nothing of the GPU.
//
// What it keeps is made at the first draw and freed by release(), while the graphics device is open.
// The destructor frees nothing, since the device may be gone by then, as with
// renderer::FrameBuffer.

#pragma once

#include <cstdint>
#include <span>

#include "polaris/core/framebuffer.h"

namespace openrac::renderer::ui {

// An RGBA8 picture, `width` x `height` pixels, its first row the top. The bytes are the caller's.
struct PictureView {
    std::span<const std::uint8_t> rgba;  // width * height * 4 bytes, R G B A.
    int width = 0;                       // Pixels.
    int height = 0;                      // Pixels.
};

// Where a picture lands in the target: its bottom left corner and size, in the target's pixels,
// rows counted from the bottom.
struct PictureRect {
    int x = 0;       // From the target's left.
    int y = 0;       // From the target's bottom.
    int width = 0;   // Pixels.
    int height = 0;  // Pixels.
};

// Draws CPU-made pictures over a framebuffer; one per user, which owns its copy on the GPU.
class PictureBlit {
public:
    PictureBlit() = default;
    PictureBlit(const PictureBlit&) = delete;
    PictureBlit& operator=(const PictureBlit&) = delete;
    PictureBlit(PictureBlit&&) = delete;
    PictureBlit& operator=(PictureBlit&&) = delete;
    ~PictureBlit() = default;

    // Uploads `picture` and blits it into `to` of `framebuffer` (0: the window's), scaled with
    // nearest filtering and its top row at the rectangle's top. A picture there is no memory for
    // is not drawn.
    void draw(unsigned framebuffer, const PictureView& picture, const PictureRect& to);

    // Frees what draw() made, while the graphics device is open.
    void release();

private:
    FrameBuffer m_picture;  // The picture, in a target so that it can be copied from.
};

}  // namespace openrac::renderer::ui
