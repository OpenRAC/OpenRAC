// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements AgxPreview with an in-place compute transform and a separate-source raster fallback.

#include "polaris/enhanced/renderer/agx.h"

#include <algorithm>
#include <array>

#include "common/log.h"
#include "common/result.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/graph/temporal_graph.h"
#include "polaris/backends/vulkan/passes/native_compute.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::enhanced {
namespace {
// Exposure is in EV; both paths retain the shader's existing supported interval.
constexpr float kExposureLimit = 4.8f;

// Restores fullscreen state shared by tone mapping and the following native-resolution HUD.
void fullscreen_target(const renderer::FrameBuffer& output) {
    renderer::gpu::set_target(output.id(), {.width = output.width(), .height = output.height()});
    renderer::gpu::set_draw_state({});
}

// Selects compute only when the existing output already supports storage, without reallocating it.
bool direct_transform(renderer::FrameBuffer& output, float exposure) {
    // Multisampled targets retain their separate-source raster path.
    if (output.samples() != 1
        || !renderer::render_opt::enabled(renderer::render_opt::Opt::AgxDirectOutput)
        || !vk::storage_texture(output.colour_texture())) {
        return false;
    }

    // The context uses this immutable shader variant for every exposure update.
    static const std::string compute = [] {
        std::string source(renderer::shaders::agx_frag);
        source.replace(0, source.find('\n'), "#version 450\n#define OPENRAC_AGX_COMPUTE 1");
        return source;
    }();

    return vk::transform_colour(output.colour_texture(), compute, exposure);
}

// Copies complete world colour before the fallback samples it, including an MSAA resolve.
Result<void> snapshot(const renderer::FrameBuffer& output, unsigned destination) {
    // The copy records synchronously on the render thread and retains its original filter.
    const auto copy = [&output, destination] {
        output.blit_to(destination, output.width(), output.height());
    };

    return vk::temporal_blit(
        "AgX colour snapshot", output.id(), destination, vk::TemporalConsumer::Shader, copy
    );
}

// Declares the complete tone-mapped output while keeping source colour separate from its attachment.
Result<void> raster_transform(const renderer::FrameBuffer& output, unsigned source) {
    const std::array inputs{source};

    const vk::TemporalTarget target{
        output.id(),
        vk::TemporalContents::Overwrite,
        renderer::graph::Aspect::Colour,
        false,
        vk::TemporalConsumer::Attachment
    };
    // The fullscreen shader writes every texel, including alpha, before HUD drawing resumes.
    return vk::temporal_raster("AgX tone mapping", target, inputs, [] {
        renderer::gpu::draw_screen();
    });
}
}  // namespace

AgxPreview::~AgxPreview() {
    release();
}

void AgxPreview::release() {
    m_copy.release();
    m_shader.release();

    m_failed = false;
}

bool AgxPreview::prepare(const renderer::FrameBuffer& output, std::string& error) {
    // The fallback samples an independent image, recreated before any graph captures its allocation.
    if ((!m_shader.id()
         && !m_shader
                 .build("AgX", renderer::shaders::gtao_vert, renderer::shaders::agx_frag, error))
        || ((m_copy.width() != output.width() || m_copy.height() != output.height())
            && !m_copy.create_colour(output.width(), output.height(), error))) {
        return false;
    }

    return true;
}

void AgxPreview::apply(renderer::FrameBuffer& output, float exposure) {
    // Missing targets and disabled enhanced rendering retain their unmodified world colour.
    if (m_failed || !renderer::enhanced_rendering_available() || output.width() <= 0
        || output.height() <= 0) {
        return;
    }

    const stats::Scope timing("AgX", stats::kGpu);

    exposure = std::clamp(exposure, -kExposureLimit, kExposureLimit);

    // The in-place path avoids a snapshot but restores the raster fallback's HUD postconditions.
    if (direct_transform(output, exposure)) {
        fullscreen_target(output);
        stats::gauge("AgX image copies", 0);
        return;
    }

    std::string error;

    // Resource preparation must finish before importing any fallback attachments.
    if (!prepare(output, error)) {
        log::error("AgX disabled: {}", error);
        m_failed = true;
        return;
    }

    stats::gauge("AgX image copies", 1);
    const auto copied = snapshot(output, m_copy.id());

    // Rejected source contents cannot feed the tone-mapping shader.
    if (!copied) {
        log::error("AgX disabled: {}", copied.error().message);
        m_failed = true;
        return;
    }

    fullscreen_target(output);
    m_shader.use();
    m_shader.set("exposure_ev", exposure);
    renderer::gpu::use_texture(0, m_copy.colour_texture());
    const auto drawn = raster_transform(output, m_copy.colour_texture());

    // A failed recording cannot be retried as a completed tone-mapped frame.
    if (!drawn) {
        log::error("AgX disabled: {}", drawn.error().message);
        m_failed = true;
    }
}
}  // namespace openrac::enhanced
