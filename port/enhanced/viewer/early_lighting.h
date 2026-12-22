// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Early lighting: diffuse light and shadow worked out at low resolution before the world draws,
// then upsampled in compute or in the mesh shader.

#pragma once

#include <array>
#include <functional>
#include <span>

#include "renderer/gl/shader.h"
#include "renderer/renderer.h"

namespace openrac::lighting {
// One RGBA8 texel per 4x4 or 2x2 render pixels stores log-encoded irradiance RGB
// and linear cascade visibility A. The 8-byte guide stores surface identity and
// Ratchet shadow visibility in its remaining bits. Cloudy views append a separate
// visibility plane for the sun. Smooth normals are borrowed from the
// depth/normal prepass; compute never derives them from depth neighbours.
class EarlyLighting {
public:
    // Returns true when the device can run the early lighting.
    static bool supported();

    // Prepare the tile for both cache dispatch and full-resolution material draws.
    void prepare_cloud_noise(const renderer::FrameInput& input);
    // Writes cached GI and shadow visibility after binding the current view's lighting inputs.
    // Returns false with `error` on graph/shader failure; callers retain full-resolution lighting.
    bool render(
        unsigned depth,
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        const std::function<void(const renderer::Shader&)>& bind_lighting,
        std::string& error
    );
    // Binds the cache to a mesh shader for this view.
    void bind(
        const renderer::Shader& shader,
        const renderer::FrameInput& input,
        const renderer::RenderState& state
    ) const;
    // Returns true when the cache was written this frame for this target and viewport.
    bool matches(const renderer::FrameInput& input, const renderer::RenderState& state) const;
    // Borrows cache buffers only for the matching view; allocations survive the frame's draws.
    std::span<const unsigned> buffers(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const;

    // Returns the coarse cache views and the resolved buffer when available.
    renderer::EarlyLightingCache cache() const {
        auto buffers = m_buffers;
        if (!m_upscaled) {
            buffers[2] = 0;
        }
        return {buffers, m_textures};
    }

    // Frees the GPU resources.
    void release();

private:
    // The size and contents of the cache a render writes.
    struct CacheLayout;
    // Returns the compute variant for Fast shadows (`fast`) and cells `s` pixels a side, built
    // on first use; nullptr, with the pass turned off and `error` set, when it does not build.
    renderer::Shader* compute_variant(bool fast, int s, std::string& error);
    // Makes the buffers and their views once, sizes them for `layout` when it changed, binds
    // them and remembers the layout.
    void size_buffers(const CacheLayout& layout);
    // Binds the cloud guides, the cloud noise, `depth`, the normals of `target` and the camera of
    // `input` to `compute`.
    void bind_inputs(
        const renderer::Shader& compute,
        unsigned depth,
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target
    ) const;
    // Runs the pass over the cells of `layout`. False with `error` set when its graph cannot run.
    bool dispatch(const CacheLayout& layout, std::string& error) const;
    bool upscale(
        unsigned depth,
        const renderer::FrameInput& input,
        const renderer::RenderTarget& target,
        const std::function<void(const renderer::Shader&)>& bind_lighting,
        std::string& error
    );
    // Binds the cloud noise to `shader`, or turns it off.
    void bind_cloud_noise(const renderer::Shader& shader, bool enabled) const;

    // Shadow filtering Soft's and Fast's, each for 2x2 and 4x4 cells (early-lighting-quarter).
    std::array<renderer::Shader, 4> m_compute;
    int m_scale = 2;  // Pixels a side of the cells the last render wrote.
    // Coarse lighting, guides, and optional per-pixel lighting; views of the two coarse buffers.
    std::array<unsigned, 3> m_buffers{};
    std::array<unsigned, 2> m_textures{};
    std::array<renderer::Shader, 2> m_upscale;  // One specialised variant for each coarse scale.
    std::size_t m_upscale_bytes = 0;
    bool m_upscaled = false;
    bool m_upscale_failed = false;
    unsigned m_cloud_noise = 0;  // Cloud noise texture.
    // Size the cache was written for.
    int m_width = 0, m_height = 0;
    unsigned m_target = 0;        // Framebuffer it was written for.
    renderer::Mat4 m_clip{};      // Clip matrix it was written for.
    std::uint64_t m_frame = 0;    // Frame it was written.
    bool m_ready = false;         // True once written.
    bool m_failed = false;        // True after a failed build.
    bool m_cloud_guides = false;  // True when the guides hold cloud visibility.
    bool m_extra_guides = false;  // True when the guide buffer has the extra plane.
};
}  // namespace openrac::lighting
