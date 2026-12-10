// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Picks the probe volumes that can reach each screen tile, on the GPU.

#pragma once
#include "enhanced/lighting/probes.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"

namespace openrac::lighting {
// Compute writes complete per-tile candidate masks. Fragments consume the
// same GPU buffer through a texture-buffer view, without selection readback.
class ProbeSelection {
public:
    // Most regions, most selected per tile, and tile side in pixels.
    static constexpr unsigned kCapacity = 1024;
    static constexpr unsigned kSelectedCapacity = 128;
    static constexpr unsigned kTileSize = 16;
    // Returns true when the device can run the selection.
    static bool supported();
    // Uploads the region `grids` and their atlas `offsets`. False with `error` set when it fails.
    bool prepare(
        std::span<const lighting::ProbeGrid> grids,
        std::span<const unsigned> offsets,
        std::string& error
    );
    // Runs the selection on the frame's `depth` texture for `camera`.
    void dispatch(unsigned depth, const renderer::Camera& camera, int width, int height);
    // Depth-matched receivers use opaque masks; others may use depth-independent tile masks.
    void bind(
        const renderer::Shader& shader,
        const renderer::Camera* camera = nullptr,
        bool depth_matched = true
    ) const;

    // Returns true when the shaders are built.
    bool available() const { return m_cull.id() != 0; }

    // Returns true once a selection has run.
    bool active() const { return available() && m_started; }

    // Frees the GPU resources.
    void release();

private:
    // Records metadata-only selection, shared by the main and secondary cameras.
    void dispatch_shortlist(const renderer::Mat4& clip, const renderer::Vec3& position) const;
    // Records depth-bounded and optional depth-independent masks after the shortlist is visible.
    void dispatch_tiles(unsigned width, unsigned height) const;
#if defined(OPENRAC_VULKAN)
    // Records the shortlist prefix and tile tail as separate dependent graph passes.
    bool dispatch_mask_graph(const renderer::Camera& camera, unsigned width, unsigned height);
#endif
    // Orders the two dispatches through Vulkan graph dependencies or OpenGL compatibility barriers.
    bool dispatch_masks(const renderer::Camera& camera, unsigned width, unsigned height);
    // Shortlist and tile mask shaders.
    renderer::Shader m_cull, m_select;
    // Region, shortlist and mask buffers.
    mutable std::array<unsigned, 3> m_buffers{};
    // Views of the main and secondary masks.
    mutable unsigned m_mask_texture = 0, m_secondary_texture = 0;
    // Clip matrix of the secondary camera.
    mutable renderer::Mat4 m_secondary_clip = renderer::identity();
    // Position of the secondary camera.
    mutable std::array<float, 3> m_secondary_position{};
    mutable bool m_secondary_valid = false;  // True when the secondary masks are current.
    // Screen size in pixels.
    int m_width = 0, m_height = 0;
    renderer::Mat4 m_clip = renderer::identity();  // Clip matrix of the main camera.
    // Makes the buffers on first use.
    void ensure_buffers() const;
    // Builds the split shortlist and tile kernels when asked for and they build, else the combined
    // one. False with `error` set when no kernel builds.
    bool build_kernels(std::string& error);
    // Packs the `grids` and their atlas `offsets` into the region block and uploads it.
    void upload_metadata(
        std::span<const lighting::ProbeGrid> grids, std::span<const unsigned> offsets
    ) const;
    // Runs the shortlist of a secondary `camera` when it changed. False, with GPU selection turned
    // off for `shader`, when the shortlist cannot run.
    bool update_secondary(const renderer::Shader& shader, const renderer::Camera& camera) const;
    unsigned m_count = 0;              // Number of regions.
    bool m_started = false;            // True once a selection has run.
    bool m_translucent_tiles = false;  // True when depth-independent tile masks exist.
};
}  // namespace openrac::lighting
