// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The heat haze of haze.h: one quad per patch, reading a copy of the picture.

#include "polaris/features/effects/haze.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/draw.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {

// A patch's constants, by the shader's names.
struct PatchConstants {
    std::array<float, 4> patch_place{};
    std::array<float, 4> patch_wave{};
};

constexpr std::array kPatchConstants{
    OPENRAC_GPU_CONSTANT(PatchConstants, patch_place),
    OPENRAC_GPU_CONSTANT(PatchConstants, patch_wave),
};

constexpr unsigned kPatchVertices = 6;  // Two triangles.

}  // namespace

Haze::~Haze() {
    release();
}

void Haze::release() {
    m_copy.release();
    m_program.release();
    m_failed = false;
}

bool Haze::prepare(const FrameBuffer& output) {
    std::string error;

    // The shader is built on first use and the copy follows the target's size; a failure turns
    // the haze off for the rest of the run.
    if ((!m_program
         && !m_program.build(
             {"Heat haze", shaders::haze_vert, shaders::haze_frag, kPatchConstants}, error
         ))
        || ((m_copy.width() != output.width() || m_copy.height() != output.height())
            && !m_copy.create(output.width(), output.height(), error))) {
        log::error("Heat haze disabled: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

void Haze::draw_patches(
    const FrameBuffer& output,
    const Mat4& m,
    std::span<const std::array<float, 5>> patches,
    float seconds
) {
    std::vector<PatchConstants> shown;

    // One quad per patch, placed and sized on the screen from the ball in the world.
    for (std::size_t i = 0; i < patches.size(); ++i) {
        const auto& p = patches[i];
        // The ball's centre in clip space; its size on the screen from its distance.
        const float x = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
        const float y = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
        const float w = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];

        // A ball behind or too near the camera, or with no radius or strength, draws nothing.
        if (!(w > 0.05f) || !(p[3] > 0.0f) || !(p[4] > 0.0f)) {
            continue;
        }

        // The projection's scale on x and y: the length of its first two rows' turn part.
        const float sx = std::hypot(m[0], m[4], m[8]);
        const float sy = std::hypot(m[1], m[5], m[9]);
        const float hx = p[3] * sx / w;
        const float hy = p[3] * sy / w;
        const float cx = x / w;
        const float cy = y / w;

        // A ball whose square lies wholly off the screen is skipped.
        if (cx - hx > 1.0f || cx + hx < -1.0f || cy - hy > 1.0f || cy + hy < -1.0f) {
            continue;
        }

        const float pixels = std::min(p[4], 1.0f) * hy * 0.5f * static_cast<float>(output.height());

        // A 2.399 phase step (about the golden angle in radians) sets the wobbles apart.
        shown.push_back(
            {.patch_place = {cx, cy, hx, hy},
             .patch_wave = {pixels, seconds, static_cast<float>(i) * 2.399f, 0.0f}}
        );
    }

    const unsigned copy = m_copy.colour_texture();
    std::vector<gpu::Draw> draws;

    // One draw for each patch that can be seen.
    for (const PatchConstants& patch : shown) {
        draws.push_back(
            {.program = &m_program,
             .constants = gpu::constants_of(patch),
             .textures = {&copy, 1},
             .count = kPatchVertices}
        );
    }

    gpu::draw_pass(
        {.name = "heat haze", .target = {output.id(), output.width(), output.height()}}, draws
    );
}

void Haze::apply(
    FrameBuffer& output,
    const Mat4& view_projection,
    std::span<const std::array<float, 5>> patches,
    float seconds
) {
    // A shader that failed to build, no patches or an empty target leave the picture as it is.
    if (m_failed || patches.empty() || output.width() <= 0 || output.height() <= 0) {
        return;
    }

    const stats::Scope timing("Heat haze", stats::kGpu);

    // A shader or copy that could not be made turned the haze off.
    if (!prepare(output)) {
        return;
    }

    // The picture as it is, read through the patches (no feedback on the target).
    output.blit_to(m_copy.id(), output.width(), output.height());

    draw_patches(output, view_projection, patches, seconds);
}

}  // namespace openrac::renderer
