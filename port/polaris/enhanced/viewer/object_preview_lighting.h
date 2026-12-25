// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Optional Forward+ shading registered with the general object viewer.

#pragma once
#include "polaris/enhanced/renderer/local_lights.h"
#include "polaris/features/scene/object_preview.h"

namespace openrac::enhanced {
// Lights the object preview with local lights. Only the render thread uses it.
class ObjectPreviewLighting final : public scene::PreviewLighting {
public:
    // True to light the preview, and true to use the reference light path.
    bool enabled = true, reference = false;
    // Replaces the preview's lights. Keeps the old ones when the new ones are rejected.
    Result<void> set_lights(std::span<const LocalLight> lights);
    std::string source() const override;
    void prepare(std::uint64_t frame) override;

    bool wants_depth() const override { return enabled && m_count >= 8; }

    void cull(unsigned depth, const renderer::Camera& camera, int width, int height) override;
    void bind(const renderer::Shader&, const renderer::Camera&, bool opaque) const override;
    void release() override;

private:
    LocalLights m_lights;     // The preview's lights.
    std::size_t m_count = 0;  // Number of lights set.
};
}  // namespace openrac::enhanced
