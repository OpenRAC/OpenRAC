// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Single-sample intermediate colour targets; optional world depth is borrowed, never freed here.

#pragma once

#include <string>

#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::enhanced::fsr3_detail {
// Owns one colour image and framebuffer on the render thread.
class FrameTarget {
public:
    FrameTarget() = default;
    // Releases colour and framebuffer while the renderer's context remains current.
    ~FrameTarget();
    FrameTarget(const FrameTarget&) = delete;
    FrameTarget& operator=(const FrameTarget&) = delete;
    // Replaces the target; `depth` is a borrowed attachment, 0 for none. `sampler` is how the
    // colour is read.
    [[nodiscard]] bool create(
        int width,
        int height,
        renderer::gpu::Format format,
        unsigned depth,
        std::string& error,
        const renderer::gpu::Sampler& sampler = renderer::gpu::kNearest
    );
    // Makes the colour anew so that compute programs can write it. False when the device cannot.
    [[nodiscard]] bool let_compute_write();
    // Releases owned objects without deleting a borrowed depth texture.
    void release();

    // Returns the colour texture name.
    [[nodiscard]] unsigned texture() const { return m_texture.id(); }

    // Returns the framebuffer name.
    [[nodiscard]] unsigned framebuffer() const { return m_framebuffer.id(); }

private:
    renderer::gpu::TextureDesc m_desc;         // What m_texture was made as.
    renderer::gpu::Texture m_texture;          // Owned, without smaller copies.
    renderer::gpu::Framebuffer m_framebuffer;  // Owned, over it and maybe a borrowed depth.
};
}  // namespace openrac::enhanced::fsr3_detail
