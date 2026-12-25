// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Optional reflection atlas owned by the same scene as the validated GI bake.

#pragma once
#include <optional>

#include "polaris/core/shader.h"
#include "polaris/enhanced/lighting/environment.h"
#include "polaris/enhanced/viewer/debug_lines.h"
#include "polaris/enhanced/viewer/environment_selection.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texture.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::lighting {
// The level's reflection captures on the GPU and their debug views. Only the render thread uses it.
class EnvironmentLighting {
public:
    EnvironmentLighting() = default;
    // Frees nothing: release() frees the textures while the context is alive.
    ~EnvironmentLighting() = default;
    // Texture ownership cannot be duplicated; the scene releases it while its context is alive.
    EnvironmentLighting(const EnvironmentLighting&) = delete;
    EnvironmentLighting& operator=(const EnvironmentLighting&) = delete;
    EnvironmentLighting(EnvironmentLighting&&) = delete;
    EnvironmentLighting& operator=(EnvironmentLighting&&) = delete;
    // Missing captures are optional; stale/corrupt captures report their rejection.
    void load(
        const std::filesystem::path& directory,
        const ProbeGrid& gi,
        std::optional<std::uint64_t> loaded_gi_hash = std::nullopt
    );
    // Binds the captures to `shader`, or turns reflections off when not `enabled`.
    void bind(
        const renderer::Shader& shader, bool enabled, const renderer::Camera* camera = nullptr
    ) const;
    // Draws every loaded capture, including boxes not selected for the current water fragment.
    void draw_debug(
        const renderer::FrameInput& input, renderer::RenderState& state, bool shown = true
    );
    // Frees the GPU resources.
    void release();

private:
    // Keeps the layout, debug lines, metadata and previews of the uploaded `asset`, and prepares
    // the tile selection of its captures.
    void adopt(const EnvironmentAsset& asset);
    // Builds the preview shader and the capture instance buffer. False with `error` set when the
    // shader does not build.
    bool build_previews(std::string& error);
    // One procedural sphere draw samples each capture directly, without spatial blending.
    bool draw_previews(
        const renderer::FrameInput& input, renderer::RenderState& state, std::string& error
    );
    EnvironmentSelection m_selection;   // Tile selection of the captures.
    DebugLines m_debug;                 // Capture debug lines.
    renderer::Shader m_preview_shader;  // Capture preview shader.
    // Preview vertex array and buffer.
    renderer::gpu::VertexInputs m_preview_inputs;
    renderer::gpu::Buffer m_preview_buffer;
    // Capture spheres to preview.
    std::vector<std::array<float, 4>> m_preview_captures;
    bool m_debug_failed =
        false;  // A failed diagnostic does not disable reflections or retry every frame.
    renderer::gpu::Texture m_texture;  // Radiance atlas texture.
    renderer::gpu::Texture
        m_brdf_texture;  // Uncompressed material lookup, independent of radiance blocks.
    mutable renderer::gpu::Texture
        m_fallback;  // Vulkan requires a valid descriptor even with zero probes.
    // Face size, and captures per atlas row.
    unsigned m_resolution = 128, m_columns = 1;
    unsigned m_alignment = 1;  // Stored radiance block extent, shared with shader addressing.
    // Capture metadata.
    std::vector<std::array<float, 4>> m_metadata;
};
}  // namespace openrac::lighting
