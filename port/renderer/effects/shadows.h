// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The hero's shadow as stencil volumes over the world (shadows.cpp, shadow_volume.h).

#pragma once
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"

namespace openrac::renderer {
// The mobys bucket's shadow pass: counts the casters' volumes in the stencil and darkens the
// pixels inside them. Its GL objects are made by init() and freed by release().
class ShadowRenderer : public BucketRenderer {
public:
    // Names the pass "ratchet shadows" in the mobys bucket.
    ShadowRenderer() : BucketRenderer("ratchet shadows", Bucket::Mobys) {}

    bool init(RenderState&, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    Result<void> record_colour(const FrameInput& input, RenderState& state) override;
    void release() override;

private:
    // Counts the volumes' `vertex_count` vertices in the stencil (inside `area` when there is
    // one), `vp` the camera's view projection.
    void count_volumes(
        const Mat4& vp, std::size_t vertex_count, const std::optional<std::array<int, 4>>& area
    );
    // Darkens the pixels the count left nonzero.
    void composite();

    // The volumes' program (stencil only) and the composite's (a full-screen triangle).
    Shader m_volume, m_composite;
    // The vertex array and the stream buffer the volumes are drawn from.
    unsigned m_vao = 0, m_buffer = 0;
};
}  // namespace openrac::renderer
