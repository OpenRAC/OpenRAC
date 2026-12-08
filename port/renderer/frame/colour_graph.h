// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Main colour attachment phases and shared graphics inputs, with OpenGL compatibility recording.
#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <string_view>

#include "common/result.h"

namespace openrac::renderer {
struct RenderTarget;
// Sky preserves colour without depth testing; world geometry also reads and writes depth.
enum class ColourAttachments {
    Colour,
    ColourOverwrite,
    ColourDepthRead,
    ColourDepthWrite,
    ColourDepth,
    ColourDepthStencil
};

// A depth test with an unconditional result may write without reading prior samples.
[[nodiscard]] constexpr ColourAttachments colour_with_depth(bool read, bool write) {
    // A test that reads depth keeps the prior samples; one that does not may skip loading them.
    if (read) {
        return write ? ColourAttachments::ColourDepth : ColourAttachments::ColourDepthRead;
    }

    return write ? ColourAttachments::ColourDepthWrite : ColourAttachments::Colour;
}

// Prepared low-level draws restore bound state; ordered bucket callbacks inherit prior bucket
// state.
enum class ColourRecording {
    Prepared,
    Ordered
};

// A vertex or index allocation kept stable through recording.
struct RasterBuffer {
    unsigned name;           // Graphics context's buffer name.
    std::size_t size;        // Number of initialized bytes.
    bool instanced = false;  // Instance attributes use the frame stream.
};

// A sampled 2D texture kept stable through recording.
struct RasterTexture {
    unsigned name = 0;                         // Zero leaves the texture unbound.
    unsigned mip_levels = 1;                   // Defined levels, beginning with base level.
    std::string_view label = "sampled input";  // Semantic name in Vulkan captures.
};

// Borrowed read-only storage and sampled images, imported before a colour callback can execute.
struct ColourInputs {
    std::span<const unsigned> buffers{};  // Stable allocation views through the enclosing scope.
    std::span<const unsigned>
        textures{};  // Complete texture images, including refraction snapshots.
    ColourRecording recording = ColourRecording::Prepared;  // Callback state contract.
    std::span<const RasterBuffer> geometry{};  // Vertex and index buffers read by raster commands.
    std::span<const RasterTexture> raster_textures{};  // Sampled images prepared by a raster pass.
    bool bound_shader_reads = false;  // Capture descriptors of a prepared shader before recording.
};

// Returns whether Vulkan colour-phase dependency declarations are enabled.
[[nodiscard]] bool colour_graph_enabled();
// Records preserved colour and optional depth around a sky/world phase on the render thread.
// Callbacks may run smaller preparation graphs; attachments and `inputs` keep stable allocations.
[[nodiscard]] Result<void> colour_pass(
    std::string_view name,
    const RenderTarget& target,
    const std::function<void()>& record,
    ColourAttachments attachments = ColourAttachments::ColourDepth,
    ColourInputs inputs = {}
);
// Orders currently bound read-only graphics descriptors before subsequent draws in this phase.
// Call after shared lighting/deformation bindings; immutable per-material uploads remain
// backend-owned.
[[nodiscard]] Result<void> graphics_shader_reads(std::string_view name);
// The attachments colour_snapshot copies.
enum class SnapshotAttachments {
    Colour,
    Depth,
    ColourDepth
};

// Snapshots the requested attachments into a separate single-sample framebuffer before refraction.
// `samples` is the source sample count; callbacks receive false for colour, true for depth.
// Allocations must remain stable through synchronous recording, including both native resolves.
[[nodiscard]] Result<void> colour_snapshot(
    const RenderTarget& source,
    unsigned destination,
    int samples,
    const std::function<void(bool)>& record,
    SnapshotAttachments attachments = SnapshotAttachments::ColourDepth
);
}  // namespace openrac::renderer
