// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The hero's shadow as stencil volumes over the world (shadows.cpp, shadow_volume.h).

#pragma once
#include "polaris/core/renderer.h"
#include "polaris/gpu/draw.h"

namespace openrac::renderer {
// The mobys bucket's shadow pass: counts the casters' volumes in the stencil and darkens the
// pixels inside them. What it draws with is made by init() and freed by release().
class ShadowRenderer : public BucketRenderer {
public:
    // Names the pass "ratchet shadows" in the mobys bucket.
    ShadowRenderer() : BucketRenderer("ratchet shadows", Bucket::Mobys) {}

    bool init(RenderState&, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    Result<void> record_colour(const FrameInput& input, RenderState& state) override;
    void release() override;

private:
    // The volumes' program (stencil only) and the composite's (a full-screen triangle).
    gpu::Program m_volume;
    gpu::Program m_composite;
    // The frame's volumes.
    gpu::Buffer m_vertices;
};
}  // namespace openrac::renderer
