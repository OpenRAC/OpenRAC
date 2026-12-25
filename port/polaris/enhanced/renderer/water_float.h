// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Persistent GPU rigid water attachments, with valid fallback descriptors on dry levels.

#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace openrac::scene {
class LevelScene;
}

#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/texel_buffer.h"
#include "polaris/gpu/texture.h"

namespace openrac::enhanced {
// Moves floating objects with the water, on the GPU. Only the render thread uses it.
class WaterFloat {
public:
    WaterFloat() = default;
    // Frees the GPU resources.
    ~WaterFloat();
    WaterFloat(const WaterFloat&) = delete;
    WaterFloat& operator=(const WaterFloat&) = delete;
    // Adds the shared water evaluator only on enhanced Vulkan builds.
    static std::string vertex_source(std::string source);
    // Allocates fallback descriptors on the render thread.
    void load();
    // Advances water once before depth, shadow and colour consumers.
    void prepare(const renderer::FrameInput& input, const scene::LevelScene* scene = nullptr);
    // Binds shared water textures and selects attachment behaviour for one group.
    void bind(const renderer::Shader& shader, bool enabled) const;
    // Releases owned poses and fallback descriptors, never the water simulation.
    void release();

private:
    // Binds the shared water maps to `shader`.
    void bind_maps(const renderer::Shader& shader) const;
    // Takes the level's floating anchors, sorted, one per position.
    void collect_anchors(const scene::LevelScene& scene);
    // Returns the index of `attachment`'s pose last frame: by identity within a short distance,
    // else by position; -1 when it is new.
    float previous_index(const std::pair<renderer::Vec3, std::uint64_t>& attachment) const;
    // Makes a record per anchor with its previous pose, none after a `reset`.
    void add_records(bool reset);
    // Runs the pose filter over the records, `dt` seconds on, with the lily `momentum`.
    void run_filter(float momentum, double dt);
    // Keeps the anchors, indexed by identity, for the next frame.
    void remember_anchors();
    renderer::Shader m_filter;              // Pose filter compute shader.
    renderer::gpu::Buffer m_anchor_buffer;  // Anchor buffer.
    // Poses of this and the last frame.
    std::array<renderer::gpu::TexelBuffer, 2> m_poses;
    unsigned m_current = 0;  // Index of the current pose buffer.
    int m_pose_count = 0;    // Number of poses.
    // Anchors of this frame and the last, each a point and an object ID.
    std::vector<std::pair<renderer::Vec3, std::uint64_t>> m_anchors, m_previous;
    // Index of each object in the last frame's anchors.
    std::unordered_map<std::uint64_t, std::size_t> m_previous_ids;
    // Anchor records to upload.
    std::vector<std::array<float, 4>> m_records;
    // Stand in for the water's bodies and maps on a dry level.
    renderer::gpu::TexelBuffer m_bodies;
    renderer::gpu::Texture m_map;
    std::uint64_t m_frame = ~std::uint64_t{0};  // Frame last prepared.
    double m_seconds = -1;                      // Time last prepared; -1 before the first.
    bool m_requested = false;                   // True when enhanced water was asked for.
    float m_momentum = -1;                      // Lily pad momentum last used; -1 before the first.
    mutable std::vector<unsigned> m_bound_shaders;  // Shaders bound this frame.
};
}  // namespace openrac::enhanced
