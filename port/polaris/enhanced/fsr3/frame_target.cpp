// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// FrameTarget allocation uses the renderer's ordinary colour attachments for intermediate passes.

#include "polaris/enhanced/fsr3/frame_target.h"

namespace openrac::enhanced::fsr3_detail {

FrameTarget::~FrameTarget() {
    release();
}

// NOLINTNEXTLINE(readability-function-size): a target's size, format, depth and sampling
bool FrameTarget::create(
    int width,
    int height,
    renderer::gpu::Format format,
    unsigned depth,
    std::string& error,
    const renderer::gpu::Sampler& sampler
) {
    release();
    m_desc = {.width = width, .height = height, .format = format, .sampler = sampler};

    // An incomplete target must never reach a fullscreen pass or SDK dispatch.
    if (!m_texture.make(m_desc)
        || !m_framebuffer.make({.colour_texture = m_texture.id(), .depth_texture = depth})) {
        error = "cannot create temporal frame target";
        release();
        return false;
    }

    return true;
}

bool FrameTarget::let_compute_write() {
    // Once is enough.
    if (!m_desc.storage) {
        m_desc.storage = true;
        m_desc.storage = m_texture.make(m_desc);
    }

    return m_desc.storage;
}

void FrameTarget::release() {
    m_framebuffer.release();
    m_texture.release();
}
}  // namespace openrac::enhanced::fsr3_detail
