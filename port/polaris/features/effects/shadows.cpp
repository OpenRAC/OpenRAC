// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shadow pass of shadows.h: depth-fail stencil counting, then one composite.

#include "polaris/features/effects/shadows.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <optional>
#include <span>
#include <vector>

#include "common/stats.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/gpu/draw.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

namespace {

// The target's pixels the volumes can cover, with a pixel of margin: only there can the stencil count end nonzero, so the clear and the composite
// stay inside it. Empty when no volume is in view; none (the whole target) when a corner lies
// at or behind the eye, where the projection gives no bound.
std::optional<gpu::Rect> volume_area(
    const Mat4& view_projection, const std::vector<Vec3>& vertices, int width, int height
) {
    float x0 = 1;
    float y0 = 1;
    float x1 = -1;
    float y1 = -1;

    // The bounds of every vertex on the screen, in normalised device coordinates.
    for (const Vec3& v : vertices) {
        const auto row = [&](int r) {
            return view_projection[r] * v[0] + view_projection[4 + r] * v[1]
                   + view_projection[8 + r] * v[2] + view_projection[12 + r];
        };
        const float w = row(3);

        // A vertex at or behind the eye has no place on the screen, so no bound is given.
        if (!(w > 1e-4f)) {
            return std::nullopt;
        }

        const float x = row(0) / w;
        const float y = row(1) / w;

        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }

    const auto pixel = [](float ndc, int size) {
        return (std::clamp(ndc, -1.0f, 1.0f) * 0.5f + 0.5f) * static_cast<float>(size);
    };

    // A box that is empty or wholly off the screen covers no pixel.
    if (x0 > x1 || y0 > y1 || x1 < -1 || y1 < -1 || x0 > 1 || y0 > 1) {
        return gpu::Rect{};
    }

    const int left = std::max(0, static_cast<int>(std::floor(pixel(x0, width))) - 1);
    const int bottom = std::max(0, static_cast<int>(std::floor(pixel(y0, height))) - 1);
    const int right = std::min(width, static_cast<int>(std::ceil(pixel(x1, width))) + 1);
    const int top = std::min(height, static_cast<int>(std::ceil(pixel(y1, height))) + 1);

    return gpu::Rect{left, bottom, std::max(0, right - left), std::max(0, top - bottom)};
}

// The frame's shadow volumes: the hero's capsules', then every caster set's.
std::vector<Vec3> frame_volumes(const FrameInput& input) {
    auto vertices =
        shadow_volumes(input.shadow_capsules, input.shadow_extrusion, input.shadow_heights);

    // Closed volumes count independently in the stencil, so every caster's join the one pass.
    for (const auto& set : input.shadow_sets) {
        const auto more = shadow_volumes(set.capsules, set.extrusion, set.heights);

        vertices.insert(vertices.end(), more.begin(), more.end());
    }

    return vertices;
}

// The constants of the volumes' program (shadow.vert).
struct VolumeConstants {
    Mat4 view_projection{};
};

constexpr std::array kVolumeConstants{OPENRAC_GPU_CONSTANT(VolumeConstants, view_projection)};

// The constants of the composite's (shadow.frag).
struct CompositeConstants {
    // The shadow's alpha is a fixed 32 of 128 (seen in game code:
    // submit_graphics_setup_command_stream).
    float opacity = 32.0f / 128.0f;
};

constexpr std::array kCompositeConstants{OPENRAC_GPU_CONSTANT(CompositeConstants, opacity)};

// A vertex of a volume is its position.
constexpr std::array kFields{gpu::VertexField{0, gpu::VertexFormat::Float3, 0}};
constexpr gpu::VertexLayout kLayout{kFields, sizeof(Vec3)};

}  // namespace

bool ShadowRenderer::init(RenderState&, std::string& error) {
    // Both programs share shadow.frag; either failing leaves the shadows off.
    return m_volume.build(
               {"shadow volumes", shaders::shadow_vert, shaders::shadow_frag, kVolumeConstants},
               error
           )
           && m_composite.build(
               {"shadow composite",
                shaders::shadow_composite_vert,
                shaders::shadow_frag,
                kCompositeConstants},
               error
           );
}

// Volume counting clears and writes stencil before the composite samples it.
Result<void> ShadowRenderer::record_colour(const FrameInput& input, RenderState& state) {
    // A failed raster pass throws; it comes back as this pass's error.
    try {
        render(input, state);
        return {};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    }
}

void ShadowRenderer::render(const FrameInput& input, RenderState& state) {
    // With the enhanced renderer's pixel shadows on, mesh.frag draws these shadows instead.
    if (renderer::enhanced_rendering_available()
        && (input.hero_pixel_shadow || input.sun_pixel_shadow)) {
        return;
    }

    const auto vertices = frame_volumes(input);

    // No caster gave a volume: nothing to count or composite.
    if (vertices.empty()) {
        return;
    }

    const VolumeConstants volume{multiply(input.camera.projection, input.camera.view)};

    // On a tiled GPU a full-screen clear and composite touch every tile of a large multisampled
    // target; the volumes of the hero's shadow cover a small part of it.
    static const bool& whole_target = stats::probe(
        "OPENRAC_SHADOW_SCISSOR_OFF",
        "Reference: hero shadow clear and composite over the whole target"
    );
    const gpu::Rect whole{0, 0, state.target.width, state.target.height};

    const auto bounds =
        whole_target ? std::nullopt
                     : volume_area(
                           volume.view_projection, vertices, state.target.width, state.target.height
                       );

    const gpu::Rect area = bounds.value_or(whole);

    // Volumes wholly off the screen leave no pixel to shade.
    if (area.width == 0 || area.height == 0) {
        return;
    }

    m_vertices.write(std::as_bytes(std::span(vertices)), gpu::Usage::Stream);

    const CompositeConstants shade;

    const std::array draws{
        // Overlapping capsules are one shadow: only how many surfaces lie behind a pixel is kept.
        gpu::Draw{
            .program = &m_volume,
            .constants = gpu::constants_of(volume),
            .channels = 0,
            .geometry = {.layout = &kLayout, .vertices = &m_vertices},
            .count = static_cast<unsigned>(vertices.size()),
            .depth = gpu::Compare::GreaterEqual,
            .stencil = gpu::Stencil::CountVolumes,
            .scissor = area,
        },
        // One triangle over the target darkens what the volumes hold, once.
        gpu::Draw{
            .program = &m_composite,
            .constants = gpu::constants_of(shade),
            .blend = gpu::kOver,
            .stencil = gpu::Stencil::WhereCounted,
            .scissor = area,
        },
    };

    gpu::draw_pass({.name = name(), .target = state.target, .stencil_area = area}, draws);
    state.stats.draw_calls += 2;
    state.stats.triangles += vertices.size() / 3 + 1;
}

void ShadowRenderer::release() {
    m_volume.release();
    m_composite.release();
    m_vertices.release();
}
}  // namespace openrac::renderer
