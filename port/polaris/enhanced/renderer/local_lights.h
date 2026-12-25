// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Authored unshadowed lights and render-thread Forward+ resources.

#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/gpu/texel_buffer.h"

namespace openrac::enhanced {
// World-space point/spot light; RGB is linear radiance, angles are radians from the spot axis.
struct LocalLight {
    // Position, linear colour, and spot axis.
    renderer::Vec3 position{}, colour{1, 1, 1}, direction{0, 0, -1};
    // Scale on the colour, and reach in world units.
    float intensity = 1, range = 10;
    // Full-strength and cut-off spot angles.
    float inner_angle = .35f, outer_angle = .6f;
    bool spot = false;  // True for a spot light.
    bool operator==(const LocalLight&) const = default;
};

// Complete masks cover up to 4096 authored lights plus the eight original game slots.
class LocalLights {
public:
    // Copies a complete authoring snapshot; rejects invalid input without changing the old lights.
    Result<void> set_lights(std::span<const LocalLight> lights);
    // Per-instance object attachments are additive to the existing authored snapshot.
    Result<void> set_attached_lights(std::span<const LocalLight> lights);
    // Captures pending edits and original lights once per game frame; called on the render thread.
    void prepare(
        std::uint64_t frame,
        const std::array<float, 64>& game,
        bool enabled,
        std::span<const renderer::PointEmitter> emitters = {}
    );
    // Generates opaque-depth and depth-independent tile masks for this view.
    bool dispatch(
        unsigned depth,
        const renderer::Camera& camera,
        int width,
        int height,
        bool force_tiles = false
    );
    // Binds all-light fallback for secondary views, compute receivers and mismatching viewports.
    void bind(
        const renderer::Shader& shader, const renderer::Camera* camera, bool depth_matched
    ) const;
    // Releases device resources and clears the authoring snapshot at level unload.
    void release();
    // Diagnostic reference switch for correctness/profiling; leaves the light table unchanged.
    std::atomic<bool> reference{false};

private:
    // Four vec4 records: position/range, radiance/backlight, direction/outer cosine, inner cosine/type.
    using Record = std::array<std::array<float, 4>, 4>;
    // Copy pending authored/attached snapshots at a captured frame boundary.
    bool capture_edits(bool new_frame, std::vector<LocalLight>& pending);
    // Packs the game's lights, the `authored` ones and the emitters into GPU records, uploading
    // only what changed.
    void upload_records(
        const std::array<float, 64>& game,
        std::span<const LocalLight> authored,
        bool authored_changed,
        bool emitters_changed
    );
    // Packs a validated authoring record into the four-vec4 GPU interface.
    static Record pack_light(const LocalLight& light);
    // Returns the game's eight lights as records: two vec4s each, colour and position swapped.
    static std::array<Record, 8> game_records(const std::array<float, 64>& game);
    // Packs `count` emitters as lights into the records from `offset`.
    void pack_emitters(std::size_t offset, std::size_t count);
    // Builds the optional culler and sizes masks, preserving the all-light fallback on failure.
    bool prepare_culling(int width, int height);
    // Creates descriptor-safe empty views, even before lights or a depth prepass exist.
    void ensure_buffers() const;
    mutable std::mutex m_mutex;  // Protects authoring edits, never held while issuing GPU commands.
    // Authored lights waiting for the frame, and attached lights.
    std::vector<LocalLight> m_pending, m_attached;
    std::vector<Record> m_records;                   // GPU records of every light.
    std::vector<renderer::PointEmitter> m_emitters;  // Point emitters of the frame.
    std::size_t m_authored_count = 0;                // Authored lights in the records.
    std::array<float, 64> m_game{};  // Detects explicit game-bank updates within a captured tick.
    // Edit counter, and the edit last uploaded.
    std::uint64_t m_revision = 0, m_uploaded_revision = ~std::uint64_t{0};
    std::uint64_t m_frame = ~std::uint64_t{0};         // Frame last prepared.
    mutable renderer::gpu::TexelBuffer m_light_table;  // The records, as the shaders read them.
    mutable renderer::gpu::TexelBuffer m_masks;        // Which lights reach each tile.
    renderer::Shader m_cull;                           // Tile culling shader.
    renderer::Mat4 m_clip{};                           // Clip matrix of the culled view.
    // Size of the culled view.
    int m_width = 0, m_height = 0;
    unsigned m_count = 0;          // Number of records.
    std::size_t m_mask_words = 0;  // Mask words per tile grid.
    // Masks ready, lights on, and culler failed.
    bool m_ready = false, m_enabled = false, m_failed = false;
};
}  // namespace openrac::enhanced
