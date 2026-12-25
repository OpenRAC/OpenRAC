// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Framebuffers made from pictures. renderer::FrameBuffer is the usual set of them.

#pragma once

#include <cstddef>
#include <span>

#include "polaris/gpu/format.h"
#include "polaris/gpu/rect.h"

namespace openrac::renderer::gpu {

// A picture that is drawn into and copied, but never read by a shader. It may have several samples
// a pixel. The destructor frees nothing: release() does, while the graphics device is open.
class Surface {
public:
    Surface() = default;
    ~Surface() = default;
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    Surface(Surface&&) = delete;
    Surface& operator=(Surface&&) = delete;

    // Makes it anew. Returns false when the device takes no such picture.
    bool make(Format format, int width, int height, int samples = 1);

    // Frees it.
    void release();

    // The backend's name of it; 0 before it is made.
    [[nodiscard]] unsigned id() const { return m_id; }

private:
    unsigned m_id = 0;
};

// The pictures of a framebuffer. Each is a texture or a surface; 0 is none.
struct Attachments {
    unsigned colour_texture = 0;
    unsigned colour_surface = 0;
    unsigned depth_texture = 0;
    unsigned depth_surface = 0;
};

// A framebuffer over pictures that others own.
class Framebuffer {
public:
    Framebuffer() = default;
    ~Framebuffer() = default;
    Framebuffer(const Framebuffer&) = delete;
    Framebuffer& operator=(const Framebuffer&) = delete;
    Framebuffer(Framebuffer&&) = delete;
    Framebuffer& operator=(Framebuffer&&) = delete;

    // Makes it anew. Returns false when the device cannot draw into these pictures together.
    bool make(const Attachments& pictures);

    // Frees it, and none of its pictures.
    void release();

    // The backend's name of it; 0 before it is made.
    [[nodiscard]] unsigned id() const { return m_id; }

private:
    unsigned m_id = 0;
};

// Reads the colour in `area` of `framebuffer`, 0 for the window, bottom row first and four values a
// pixel. It waits for the GPU. Pixels outside the framebuffer keep the value they had.
void read(unsigned framebuffer, const Rect& area, std::span<std::byte> bytes);

// The same as floats, from a framebuffer in half floats.
void read(unsigned framebuffer, const Rect& area, std::span<float> values);

}  // namespace openrac::renderer::gpu
