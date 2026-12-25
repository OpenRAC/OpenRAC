// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The previous frame's joint matrices of the skinned objects, kept on the GPU for skinned motion
// vectors.

#pragma once
#include <span>
#include <vector>

#include "polaris/core/math.h"
#include "polaris/gpu/texture.h"

namespace openrac::enhanced::fsr3_detail {
// Exact previous displayed joints, including deterministic padding at the end of each image.
class PaletteHistory {
public:
    // Frees the texture.
    ~PaletteHistory();
    PaletteHistory() = default;
    PaletteHistory(const PaletteHistory&) = delete;
    PaletteHistory& operator=(const PaletteHistory&) = delete;
    // Stores `palette` as the previous joints for the next frame.
    void update(std::span<const renderer::Mat4> palette);
    // Frees the texture.
    void release();

    // Returns the texture of the previous joints.
    [[nodiscard]] unsigned texture() const { return m_texture.id(); }

private:
    // Copies `palette` into `rows` zero-padded rows and uploads them; with
    // `reuse` the copy and the texture keep their allocation when the rows match.
    void upload(std::span<const renderer::Mat4> palette, std::size_t rows, bool reuse);
    renderer::gpu::Texture m_texture;  // Texture of the previous joints.
    // Joints stored, and texture rows.
    std::size_t m_count = 0, m_rows = 0;
    std::vector<renderer::Mat4> m_data;  // Joints of the last frame.
};
}  // namespace openrac::enhanced::fsr3_detail
