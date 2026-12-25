// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Picks the reflection captures that can reach each screen tile, on the GPU.

#pragma once
#include <span>
#include <string>

#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/texel_buffer.h"

namespace openrac::lighting {
// Conservative candidate masks for up to 512 captures per 16x16 tile; transparent receivers need no depth bound.
class EnvironmentSelection {
public:
    // Tile side in pixels.
    static constexpr unsigned kTileSize = 16;
    // Uploads the capture `metadata`. False with `error` set when it fails.
    bool prepare(std::span<const std::array<float, 4>> metadata, std::string& error);
    // A missing camera deliberately selects the full-probe reference path.
    void bind(const renderer::Shader& shader, const renderer::Camera* camera = nullptr) const;
    // Frees the GPU resources.
    void release();

private:
    // Makes the mask buffer on first use.
    void ensure_buffer() const;
    // Writes complete tile masks for a changed view; false selects the full-probe fallback.
    bool dispatch(const renderer::Camera& camera, const renderer::gpu::Rect& viewport) const;
    renderer::Shader m_cull;                               // Tile culling shader.
    unsigned m_count = 0;                                  // Number of captures.
    mutable renderer::gpu::TexelBuffer m_metadata;         // The captures' places and sizes.
    mutable renderer::gpu::TexelBuffer m_masks;            // Which captures reach each tile.
    mutable renderer::Mat4 m_clip = renderer::identity();  // Clip matrix of the last masks.
    // Viewport of the last masks.
    mutable renderer::gpu::Rect m_viewport{};
    mutable std::array<float, 2> m_jitter_margin{};  // Conservative clip-space tile padding.
    mutable bool m_started = false;                  // True once masks were written.
};
}  // namespace openrac::lighting
