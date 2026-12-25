// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The environment selection pass (environment_selection.h): its buffer, its compute pass and its
// bindings.

#include "polaris/enhanced/viewer/environment_selection.h"

#include "common/log.h"
#include "enhanced_viewer_shaders.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/enhanced/lighting/environment.h"
#include "polaris/enhanced/renderer/compute_graph.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"

namespace openrac::lighting {
using renderer::gpu::bytes_of;
using renderer::gpu::Format;
using renderer::gpu::Usage;

namespace {
constexpr unsigned kMaskUnit = 21, kMetadataUnit = 22;
static_assert(
    kEnvironmentProbeLimit == 512
);  // Sixteen words in the shared compute/fragment layout.
constexpr unsigned kMaskWords = kEnvironmentProbeLimit / 32;
constexpr unsigned kTileWords = 1 + kMaskWords;
}  // namespace

void EnvironmentSelection::ensure_buffer() const {
    // The buffers are made once.
    if (m_masks.buffer() != 0) {
        return;
    }

    const std::array<unsigned, 1> no_masks{};
    const std::array<float, 4> no_metadata{};

    m_masks.write(bytes_of(no_masks), Format::R32Whole, Usage::Stream);
    m_metadata.write(bytes_of(no_metadata), Format::Rgba32Float, Usage::Static);
}

bool EnvironmentSelection::prepare(
    std::span<const std::array<float, 4>> metadata, std::string& error
) {
    release();

    // The metadata must be whole captures, no more than the capture limit.
    if (!renderer::enhanced_rendering_available() || metadata.empty()
        || metadata.size() % kEnvironmentMetadataStride != 0
        || metadata.size() / kEnvironmentMetadataStride > kEnvironmentProbeLimit) {
        return false;
    }

    m_count = static_cast<unsigned>(metadata.size() / kEnvironmentMetadataStride);
    ensure_buffer();
    m_metadata.write(bytes_of(metadata), Format::Rgba32Float, Usage::Static);
    const auto limits = renderer::gpu::limits();

    // Metadata also serves the reference path if compute preparation is unavailable. The pass
    // needs a storage place past slot 8.
    if (!limits.compute || limits.storage_slots <= 8) {
        return false;
    }

    // The pass fails if its shader does not build.
    if (!m_cull.build_compute(
            "tiled environment-probe culling", shaders::environment_selection_comp, error
        )) {
        return false;
    }

    return true;
}

bool EnvironmentSelection::dispatch(
    const renderer::Camera& camera, const renderer::gpu::Rect& viewport
) const {
    // Selection needs its shader and a viewport.
    if (!m_cull.id() || viewport.width <= 0 || viewport.height <= 0) {
        return false;
    }

    const auto clip =
        renderer::multiply(camera.unjittered_projection.value_or(camera.projection), camera.view);
    const auto margin = camera.temporal_jitter_margin;

    // The masks cover every temporal sample and stay valid while the base camera does.
    if (m_started && clip == m_clip && viewport == m_viewport && margin == m_jitter_margin) {
        return true;
    }

    const auto x = (unsigned(viewport.width) + kTileSize - 1) / kTileSize;
    const auto y = (unsigned(viewport.height) + kTileSize - 1) / kTileSize;
    const auto words = std::size_t(x) * y * kTileWords;

    // The buffer is sized again only when the tile count changes.
    if (m_masks.size() != words * sizeof(unsigned)) {
        m_masks.reserve(words * sizeof(unsigned), Format::R32Whole, Usage::Stream);
    }

    renderer::gpu::use_storage(8, m_masks);
    m_cull.use();
    m_cull.set("world_to_clip", clip);
    m_cull.set("tile_extent", float(viewport.width), float(viewport.height));

    if (margin != m_jitter_margin) {
        m_cull.set("tile_jitter_margin", margin[0], margin[1]);
    }

    m_cull.set("capture_count", static_cast<int>(m_count));
    m_cull.set("capture_boxes", kMetadataUnit);
    renderer::gpu::use_texels(kMetadataUnit, m_metadata);
    const std::array<enhanced::ComputeOutput, 1> outputs{
        {{m_masks.buffer(), words * sizeof(unsigned)}}
    };
    std::string error;

    // Export complete masks for water and chrome; metadata stays an explicit read-only graph input.
    if (!enhanced::run_compute_graph(
            "environment probe tiles", outputs, [&] { renderer::gpu::dispatch(x, y); }, error
        )) {
        log::warn("environment probe graph unavailable: {}", error);
        return false;
    }

    m_started = true;
    m_clip = clip;
    m_viewport = viewport;
    m_jitter_margin = margin;

    return true;
}

void EnvironmentSelection::bind(
    const renderer::Shader& shader, const renderer::Camera* camera
) const {
    const auto location = shader.uniform("environment_tiled");
    const auto metadata = shader.uniform("environment_metadata");

    // Programs without environment selection need no binding.
    if (location < 0 && metadata < 0) {
        return;
    }

    ensure_buffer();  // A descriptor-safe fallback is required even when the uniform disables tiles.
    const renderer::gpu::Rect viewport = renderer::gpu::target_area();
    const bool tiled = location >= 0 && camera && dispatch(*camera, viewport);

    shader.use();
    shader.set(location, tiled ? 1 : 0);
    shader.set(
        "environment_tile_view",
        float(viewport.x),
        float(viewport.y),
        float(viewport.width),
        float(viewport.height)
    );
    shader.set("environment_tiles", kMaskUnit);
    renderer::gpu::use_texels(kMaskUnit, m_masks);
    shader.set(metadata, kMetadataUnit);
    renderer::gpu::use_texels(kMetadataUnit, m_metadata);
}

void EnvironmentSelection::release() {
    m_cull.release();

    m_masks.release();
    m_metadata.release();
    m_count = 0;
    m_started = false;
    m_viewport = {};
    m_jitter_margin = {};
}
}  // namespace openrac::lighting
