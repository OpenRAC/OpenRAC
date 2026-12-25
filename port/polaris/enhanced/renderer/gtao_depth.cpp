// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GTAO depth hierarchy allocation and dispatch; synchronisation belongs to the pass graph or reference path.

#include "polaris/enhanced/renderer/gtao_depth.h"

#include <utility>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {
// A 96-pixel maximum horizon and distance/8 mip selection address at most four half-size levels.
constexpr unsigned kMaxLevels = 4;
// Two FP32 values per cell, matching std430 vec2 and RG32F texel-buffer storage.
constexpr unsigned kCellBytes = 8;
// The depth reducer and sampler use separate bindings from GTAO's horizon output at binding 11.
constexpr unsigned kDepthBinding = 12;
constexpr unsigned kDepthUnit = 3;
// Reduction kernels use eight-by-eight workgroups, matching gtao_depth.comp.
constexpr int kWorkgroupSize = 8;

// Plans only the depth levels addressable by GTAO's maximum horizon footprint.
std::vector<GtaoDepthLevel> depth_levels(int width, int height) {
    std::vector<GtaoDepthLevel> levels;
    std::uint64_t bytes = 0;

    // Ceil division keeps odd viewport edges present at every level.
    for (unsigned level = 0; level < kMaxLevels; ++level) {
        width = width / 2 + width % 2;
        height = height / 2 + height % 2;
        const std::uint64_t size =
            static_cast<std::uint64_t>(width) * static_cast<unsigned>(height) * kCellBytes;
        levels.push_back({width, height, bytes, size});
        bytes += size;

        // A one-cell level already bounds the complete input; further reductions would duplicate it.
        if (width == 1 && height == 1) {
            break;
        }
    }

    return levels;
}
}  // namespace

GtaoDepth::~GtaoDepth() {
    release();
}

bool GtaoDepth::prepare(int width, int height) {
    // The hierarchy is optional and never changes the reference path's allocations.
    if (m_failed || width < 1 || height < 1) {
        return false;
    }

    std::string error;

    // Compile once; changing viewport size only replaces storage.
    if (!m_program.id()
        && !m_program.build_compute("GTAO depth bounds", shaders::gtao_depth_comp, error)) {
        log::error("GTAO depth: {}", error);
        m_failed = true;
        return false;
    }

    // Reusing the allocation avoids per-frame device memory churn.
    if (m_width == width && m_height == height) {
        return true;
    }

    auto levels = depth_levels(width, height);
    const std::uint64_t bytes = levels.back().offset + levels.back().bytes;

    // Texel indices must fit both the device view limit and the shader's signed offsets.
    if (bytes / kCellBytes > renderer::gpu::limits().buffer_texels) {
        return false;
    }

    m_levels_buffer.reserve(bytes, renderer::gpu::Format::Rg32Float, renderer::gpu::Usage::Stream);
    m_width = width;
    m_height = height;
    m_levels = std::move(levels);

    return true;
}

void GtaoDepth::build_level(unsigned depth, unsigned level) {
    const stats::Scope timing("GTAO depth mip", stats::kGpu);
    const auto& destination = m_levels.at(level);
    const int width = level ? m_levels[level - 1].width : m_width;
    const int height = level ? m_levels[level - 1].height : m_height;

    m_program.use();
    renderer::gpu::use_texture(0, depth);
    renderer::gpu::use_storage(kDepthBinding, m_levels_buffer);
    m_program.set("first_level", level == 0);
    m_program.set("source_width", width);
    m_program.set("source_height", height);
    m_program.set(
        "source_offset", level ? static_cast<int>(m_levels[level - 1].offset / kCellBytes) : 0
    );
    m_program.set("destination_offset", static_cast<int>(destination.offset / kCellBytes));
    renderer::gpu::dispatch(
        static_cast<unsigned>((destination.width + kWorkgroupSize - 1) / kWorkgroupSize),
        static_cast<unsigned>((destination.height + kWorkgroupSize - 1) / kWorkgroupSize)
    );
}

void GtaoDepth::bind(const Shader& evaluate, bool enabled) const {
    evaluate.set("hi_z_levels", enabled ? static_cast<int>(sampled_levels().size()) : 0);
    evaluate.set("hi_z_depth", kDepthUnit);
    renderer::gpu::use_texels(kDepthUnit, enabled ? m_levels_buffer.texture() : 0);
}

std::span<const GtaoDepthLevel> GtaoDepth::sampled_levels() const {
    // An in-bounds tap cannot be farther than the viewport diagonal. Pad each axis for rounding
    // the tap to a pixel. The horizon shader first reaches level n at a distance of 8 * 2^n.
    const auto x = static_cast<std::uint64_t>(m_width) + 1;
    const auto y = static_cast<std::uint64_t>(m_height) + 1;
    const auto diagonal_squared = x * x + y * y;
    std::size_t count = m_levels.size();

    // Drop the coarsest levels whose 8-texel step at that level is larger than the target's
    // diagonal.
    while (count > 1) {
        const auto distance = std::uint64_t{8} << (count - 1);

        // This level's step fits the diagonal, so it is kept.
        if (distance * distance <= diagonal_squared) {
            break;
        }

        --count;
    }

    return levels().first(count);
}

void GtaoDepth::release() {
    m_levels_buffer.release();
    m_width = 0;
    m_height = 0;
    m_levels.clear();
    m_failed = false;
    m_program.release();
}
}  // namespace openrac::renderer
