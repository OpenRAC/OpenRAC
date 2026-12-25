// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's depth blur of photo_dof.h: the focus pull into a 1x1 target, then the blur.

#include "polaris/features/effects/photo_dof.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/core/renderer.h"
#include "polaris/features/effects/photo_dof_sources.h"
#include "polaris/gpu/draw.h"

namespace openrac::renderer {
using namespace openrac::shader_sources::renderer_effects_photo_dof;

namespace {
constexpr float kWidest = 0.03f;    // the widest blur circle's radius, a share of the height
constexpr float kFocusRate = 7.0f;  // how fast the focus pulls to a new distance, per second

// The focus pull's constants, by the shader's names.
struct FocusConstants {
    std::array<float, 4> lens{};
    std::array<float, 2> focus{};
    std::array<float, 2> texel{};
    float follow = 0.0f;
};

constexpr std::array kFocusConstants{
    OPENRAC_GPU_CONSTANT(FocusConstants, lens),
    OPENRAC_GPU_CONSTANT(FocusConstants, focus),
    OPENRAC_GPU_CONSTANT(FocusConstants, texel),
    OPENRAC_GPU_CONSTANT(FocusConstants, follow),
};

// The blur's constants, by the shader's names.
struct BlurConstants {
    std::array<float, 4> lens{};
    std::array<float, 2> texel{};
    float radius = 0.0f;
    float range = 0.0f;
};

constexpr std::array kBlurConstants{
    OPENRAC_GPU_CONSTANT(BlurConstants, lens),
    OPENRAC_GPU_CONSTANT(BlurConstants, texel),
    OPENRAC_GPU_CONSTANT(BlurConstants, radius),
    OPENRAC_GPU_CONSTANT(BlurConstants, range),
};
}  // namespace

PhotoDof::~PhotoDof() {
    release();
}

void PhotoDof::release() {
    m_copy.release();
    m_out.release();
    m_focus[0].release();
    m_focus[1].release();
    m_focus_program.release();
    m_program.release();
    m_focus_known = false;
    m_failed = false;
}

bool PhotoDof::prepare(const FrameBuffer& output) {
    std::string error;

    const bool built =
        (m_program
         || m_program.build({"Photo depth blur", kVertex, kFragment, kBlurConstants}, error))
        && (m_focus_program
            || m_focus_program
                   .build({"Photo focus", kVertex, kFocusFragment, kFocusConstants}, error));
    const bool sized =
        built
        && ((m_copy.width() == output.width() && m_copy.height() == output.height()
             && m_copy.float_colour() == output.float_colour())
            || m_copy
                   .create(output.width(), output.height(), error, 1, false, output.float_colour()))
        && ((m_out.width() == output.width() && m_out.height() == output.height()
             && m_out.float_colour() == output.float_colour())
            || m_out
                   .create(output.width(), output.height(), error, 1, false, output.float_colour()))
        && (m_focus[0].id() || m_focus[0].create(1, 1, error, 1, false, true))
        && (m_focus[1].id() || m_focus[1].create(1, 1, error, 1, false, true));

    // Without its shaders or targets the picture stays as drawn.
    if (!sized) {
        log::error("photo mode: depth blur off: {}", error);
        m_failed = true;
        return false;
    }

    return true;
}

void PhotoDof::pull_focus(
    const FrameBuffer& output,
    const std::array<float, 4>& lens,
    std::array<float, 2> focus,
    std::array<float, 2> texel,
    float seconds
) {
    // The focus pull: from the last frame's distance, at once on the first frame.
    const FrameBuffer& last = m_focus[m_focus_now];
    const FrameBuffer& next = m_focus[1 - m_focus_now];

    // The first frame reads a target nothing has written yet: it is cleared first, since Vulkan
    // refuses to sample undefined contents.
    if (!m_focus_known) {
        gpu::clear({last.id(), 1, 1}, {});
    }

    const FocusConstants constants{
        .lens = lens,
        .focus = focus,
        .texel = texel,
        .follow = m_focus_known ? 1.0f - std::exp(-kFocusRate * std::max(seconds, 0.0f)) : 1.0f,
    };
    const std::array textures{output.depth_texture(), last.colour_texture()};

    const gpu::Draw draw{
        .program = &m_focus_program,
        .constants = gpu::constants_of(constants),
        .textures = textures,
    };

    gpu::draw_pass(
        {.name = "photo focus", .target = {next.id(), 1, 1}, .contents = gpu::Contents::Replace},
        {&draw, 1}
    );
    m_focus_now = 1 - m_focus_now;
    m_focus_known = true;
}

void PhotoDof::blur(
    FrameBuffer& output,
    const std::array<float, 4>& lens,
    std::array<float, 2> texel,
    float amount,
    float range
) {
    const FrameBuffer& next = m_focus[m_focus_now];

    // The blur: read from a copy, drawn to its own target, copied back (reading the depth too).
    output.blit_to(m_copy.id(), output.width(), output.height());

    const BlurConstants constants{
        .lens = lens,
        .texel = texel,
        .radius = std::clamp(amount, 0.0f, 1.0f) * kWidest * static_cast<float>(output.height()),
        .range = std::max(range, 0.0f),
    };
    const std::array textures{
        m_copy.colour_texture(), output.depth_texture(), next.colour_texture()
    };
    const gpu::Draw draw{
        .program = &m_program,
        .constants = gpu::constants_of(constants),
        .textures = textures,
    };

    gpu::draw_pass(
        {.name = "photo depth blur",
         .target = {m_out.id(), output.width(), output.height()},
         .contents = gpu::Contents::Replace},
        {&draw, 1}
    );
    m_out.blit_to(output.id(), output.width(), output.height());
}

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
void PhotoDof::apply(
    FrameBuffer& output,
    const Mat4& projection,
    float amount,
    float range,
    std::array<float, 2> focus,
    float seconds
) {
    // Off, failed before, or nothing to read.
    if (m_failed || !(amount > 0.0f) || output.width() <= 0 || output.height() <= 0
        || output.depth_texture() == 0) {
        m_focus_known = false;
        return;
    }

    const stats::Scope timing("Photo depth blur", stats::kGpu);

    // Without its shaders or targets the picture stays as drawn.
    if (!prepare(output)) {
        return;
    }

    const std::array<float, 4> lens{projection[10], projection[11], projection[14], projection[15]};

    const std::array<float, 2> texel{
        1.0f / static_cast<float>(output.width()), 1.0f / static_cast<float>(output.height())
    };

    pull_focus(output, lens, focus, texel, seconds);
    blur(output, lens, texel, amount, range);
}

}  // namespace openrac::renderer
