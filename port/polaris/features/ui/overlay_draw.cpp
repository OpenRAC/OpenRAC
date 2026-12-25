// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The overlay's draw (overlay_draw.h): the list's positions turned into device coordinates, each
// picture uploaded smooth (mipmapped) or by the nearest texel, and the blending each run asks for.

#include "polaris/features/ui/overlay_draw.h"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "common/log.h"
#include "polaris/core/renderer.h"
#include "polaris/features/ui/overlay_draw_sources.h"
#include "polaris/features/ui/overlay_images.h"
#include "polaris/gpu/draw.h"

namespace openrac::renderer::ui {

namespace {

// The picture's positions to device coordinates, y down; colours as they come, times the texel of
// the run's picture (a plain white one for rectangles and text).
using shader_sources::renderer_ui_overlay_draw::kVertex;

using shader_sources::renderer_ui_overlay_draw::kFragment;

constexpr std::array<std::uint8_t, 4> kWhite{255, 255, 255, 255};

// The shader's inputs in an OverlayVertex.
constexpr std::array kFields{
    gpu::VertexField{0, gpu::VertexFormat::Float2, offsetof(OverlayVertex, x)},
    gpu::VertexField{1, gpu::VertexFormat::Float2, offsetof(OverlayVertex, u)},
    gpu::VertexField{2, gpu::VertexFormat::UnitByte4, offsetof(OverlayVertex, rgba)},
};

constexpr gpu::VertexLayout kLayout{kFields, sizeof(OverlayVertex)};

// Returns how `blend`, which the list has already checked is one it has, mixes. In each the frame's
// alpha is kept. Subtract is the game's own "destination minus source * alpha" (the GS pass of
// polaris/features/world/gs_pass.h).
gpu::Blend mix_of(OverlayBlend blend) {
    gpu::Blend mix = gpu::kOver;

    // Add and Subtract keep all of the frame's colour.
    if (blend != OverlayBlend::Alpha) {
        mix.target = gpu::Factor::One;
    }

    // Subtract takes the colour away from it.
    if (blend == OverlayBlend::Subtract) {
        mix.op = gpu::BlendOp::TargetMinusSource;
    }

    return mix;
}

}  // namespace

bool OverlayDraw::ready() {
    // After a failed build the overlay stays off.
    if (m_failed) {
        return false;
    }

    // The program is built on the first draw.
    if (!m_program) {
        std::string error;

        // A shader that fails to build turns the overlay off for the session.
        if (!m_program.build({"mod overlay", kVertex, kFragment}, error)) {
            log::warn("what mods draw over the game cannot be drawn: {}", error);
            m_failed = true;
            return false;
        }
    }

    return true;
}

unsigned OverlayTextures::texture(int image) {
    // No picture means the plain white texture, made on its first use.
    if (image <= 0) {
        // The white texture is made once.
        if (m_white.id() == 0) {
            m_white.write(1, 1, kWhite, gpu::Filter::Nearest);
        }

        return m_white.id();
    }

    // A picture already uploaded reuses its texture.
    if (const auto it = m_textures.find(image); it != m_textures.end()) {
        return it->second.id();
    }

    const auto picture = overlay_images::find(image);

    // A picture the mods let go has no texture.
    if (picture == nullptr) {
        return 0;
    }

    gpu::Texture& texture = m_textures[image];

    texture.write(
        picture->width,
        picture->height,
        picture->rgba,
        picture->smooth ? gpu::Filter::Smooth : gpu::Filter::Nearest
    );

    return texture.id();
}

void OverlayTextures::sweep() {
    const std::uint64_t changes = overlay_images::changes();

    // Nothing changed in the pictures since the last sweep.
    if (changes == m_swept) {
        return;
    }

    m_swept = changes;
    std::erase_if(m_textures, [](auto& item) {
        // A texture whose picture is still held is kept.
        if (overlay_images::find(item.first) != nullptr) {
            return false;
        }

        item.second.release();
        return true;
    });
}

void OverlayDraw::draw(
    unsigned framebuffer, int width, int height, std::span<const OverlayVertex> vertices
) {
    const OverlayBatch all{0, static_cast<std::uint32_t>(vertices.size()), OverlayBlend::Alpha, 0};

    draw(framebuffer, width, height, vertices, {&all, 1});
}

void OverlayDraw::draw(
    unsigned framebuffer,
    int width,
    int height,
    std::span<const OverlayVertex> vertices,
    std::span<const OverlayBatch> batches
) {
    // Nothing to draw, no target, or no shader means no pass.
    if (vertices.empty() || width <= 0 || height <= 0 || !ready()) {
        return;
    }

    m_textures.sweep();
    m_vertices.write(std::as_bytes(vertices), gpu::Usage::Stream);
    // The draws point at their textures, which therefore stay where they are.
    std::vector<unsigned> textures(batches.size());
    std::vector<gpu::Draw> draws;

    // The runs are drawn in order, so later ones draw over earlier ones.
    for (std::size_t i = 0; i < batches.size(); ++i) {
        const OverlayBatch& batch = batches[i];

        textures[i] = m_textures.texture(batch.image);

        // An empty run, a run whose picture is gone or one past the vertices is skipped.
        if (batch.count == 0 || textures[i] == 0
            || static_cast<std::size_t>(batch.first) + batch.count > vertices.size()) {
            continue;
        }

        draws.push_back(
            {.program = &m_program,
             .textures = {&textures[i], 1},
             .blend = mix_of(batch.blend),
             .geometry = {.layout = &kLayout, .vertices = &m_vertices},
             .first = batch.first,
             .count = batch.count}
        );
    }

    gpu::draw_pass({.name = "mod overlay", .target = {framebuffer, width, height}}, draws);
}

void OverlayTextures::release() {
    // Every picture's texture goes.
    for (auto& [image, texture] : m_textures) {
        texture.release();
    }

    m_textures.clear();
    m_swept = 0;
    m_white.release();
}

void OverlayDraw::release() {
    m_vertices.release();
    m_program.release();
    m_failed = false;
}

}  // namespace openrac::renderer::ui
