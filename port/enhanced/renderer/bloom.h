// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Subtle multi-resolution bloom for the enhanced renderer.

#pragma once

#include <array>
#include <string>
#include <string_view>

#include "common/result.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"
#include "renderer/settings/bloom_settings.h"

namespace openrac::enhanced {

// The enhanced bloom pass: a blur pyramid added onto the world colour. Only the render thread uses
// it.
class Bloom {
public:
    // Holds no GPU resources until first used.
    Bloom() = default;
    // Frees the GPU resources.
    ~Bloom();
    // Owns GPU objects, so it is neither copied nor moved.
    Bloom(const Bloom&) = delete;
    Bloom& operator=(const Bloom&) = delete;
    Bloom(Bloom&&) = delete;
    Bloom& operator=(Bloom&&) = delete;

    // Applies additive bloom to completed world colour.
    void apply(renderer::FrameBuffer& output, const renderer::BloomSettings& settings = {});

    // Releases graphics resources on their owning context.
    void release();

private:
    // Most levels of the pyramid.
    static constexpr int kMaxLevels = 5;

    // Sizes the pyramid for the output. False with `error` set when it fails.
    // Builds the programs and the vertex array on first use. False with `error` set when it fails.
    [[nodiscard]] bool build(std::string& error);
    [[nodiscard]] bool prepare(int width, int height, std::string& error);
    // Draws pass `name` from `source` into `output`, adding to it when `additive`.
    [[nodiscard]] Result<void> draw(
        std::string_view name, renderer::FrameBuffer& output, unsigned source, bool additive
    );
    // Runs the down and up passes and adds the result to `output`.
    [[nodiscard]] Result<void> draw_pyramid(
        renderer::FrameBuffer& output, const renderer::BloomSettings& settings
    );

    // The pyramid's levels.
    std::array<renderer::FrameBuffer, kMaxLevels> m_levels{};
    int m_count = 0;  // Levels in use.

    renderer::Shader m_downsample;  // Downsample shader.
    renderer::Shader m_upsample;    // Upsample shader.
    renderer::Shader m_composite;   // Composite shader.

    unsigned m_vao = 0;     // Vertex array.
    bool m_failed = false;  // True after a failed build.
};

}  // namespace openrac::enhanced
