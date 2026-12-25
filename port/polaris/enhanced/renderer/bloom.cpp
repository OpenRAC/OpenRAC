// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Gaussian reduction into RGBA8 targets, then additive reconstruction and composition.

#include "polaris/enhanced/renderer/bloom.h"

#include <algorithm>
#include <utility>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/backends/vulkan/graph/temporal_graph.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::enhanced {
Bloom::~Bloom() {
    release();
}

void Bloom::release() {
    // Release every level of the pyramid.
    for (auto& level : m_levels) {
        level.release();
    }

    m_count = 0;
    m_downsample.release();
    m_upsample.release();
    m_composite.release();
    m_failed = false;
}

bool Bloom::build(std::string& error) {
    // Both bloom programs are built on first use.
    if (!m_downsample.id()
        && (!m_downsample.build(
                "bloom gaussian downsample",
                renderer::shaders::gtao_vert,
                renderer::shaders::bloom_downsample_frag,
                error
            )
            || !m_upsample.build(
                "bloom upsample",
                renderer::shaders::gtao_vert,
                renderer::shaders::bloom_upsample_frag,
                error
            )
            || !m_composite.build(
                "bloom composite",
                renderer::shaders::gtao_vert,
                renderer::shaders::bloom_composite_frag,
                error
            ))) {
        return false;
    }

    return true;
}

bool Bloom::prepare(int width, int height, std::string& error) {
    // The programs and the vertex array must be ready.
    if (!build(error)) {
        return false;
    }

    m_count = 0;

    // Each level halves the size of the one above.
    for (auto& level : m_levels) {
        width = std::max(1, (width + 1) / 2);
        height = std::max(1, (height + 1) / 2);

        // A level is made again only when its size changed.
        if ((level.width() != width || level.height() != height)
            && !level.create_colour(width, height, error)) {
            return false;
        }

        ++m_count;

        // The pyramid stops at one texel.
        if (width == 1 && height == 1) {
            break;
        }
    }

    // Release the levels the smaller pyramid no longer uses.
    for (int i = m_count; i < kMaxLevels; ++i) {
        m_levels[i].release();
    }

    return true;
}

Result<void> Bloom::draw(
    std::string_view name, renderer::FrameBuffer& output, unsigned source, bool additive
) {
    renderer::gpu::set_target(output.id(), {.width = output.width(), .height = output.height()});
    renderer::gpu::DrawState how{};

    // Upsampling adds onto the level above.
    if (additive) {
        how.blend.target = renderer::gpu::Factor::One;
        how.channels = renderer::gpu::kAllChannels & ~renderer::gpu::kAlpha;
    }

    renderer::gpu::set_draw_state(how);
    renderer::gpu::use_texture(0, source);

    const vk::TemporalTarget target{
        output.id(),
        additive ? vk::TemporalContents::Preserve : vk::TemporalContents::Overwrite,
        renderer::graph::Aspect::Colour,
        false,
        vk::TemporalConsumer::Attachment
    };
    const std::array inputs{source};

    return vk::temporal_raster(name, target, inputs, [] { renderer::gpu::draw_screen(); });
}

Result<void> Bloom::draw_pyramid(
    renderer::FrameBuffer& output, const renderer::BloomSettings& settings
) {
    const auto* source = &output;

    // Downsample through the pyramid.
    for (int i = 0; i < m_count; ++i) {
        auto& level = m_levels[i];

        m_downsample.use();
        m_downsample.set("tex_T0", 0);
        m_downsample.set("first_pass", i == 0 ? 1 : 0);
        m_downsample.set("threshold", settings.threshold);
        m_downsample.set("knee", settings.knee);
        const auto reduced = draw("bloom downsample", level, source->colour_texture(), false);

        // A failed pass is passed on.
        if (!reduced) {
            return unexpected(reduced.error());
        }

        source = &level;
    }

    // Add the low level directly to the higher attachment through blending.
    for (int i = m_count - 2; i >= 0; --i) {
        auto& high = m_levels[i];

        m_upsample.use();
        m_upsample.set("tex_T0", 0);
        m_upsample.set("output_size", float(high.width()), float(high.height()));
        m_upsample.set("scatter", settings.scatter);
        const auto spread = draw("bloom upsample", high, m_levels[i + 1].colour_texture(), true);

        // A failed pass is passed on.
        if (!spread) {
            return unexpected(spread.error());
        }
    }

    m_composite.use();
    m_composite.set("tex_T0", 0);
    m_composite.set("strength", settings.strength);
    m_composite.set("output_size", float(output.width()), float(output.height()));

    return draw("bloom composite", output, m_levels[0].colour_texture(), true);
}

void Bloom::apply(renderer::FrameBuffer& output, const renderer::BloomSettings& settings) {
    // Bloom runs only with enhanced rendering, when on and the target is drawn.
    if (m_failed || !settings.enabled || settings.strength <= 0.0f || output.width() <= 1
        || output.height() <= 1 || !renderer::enhanced_rendering_available()) {
        return;
    }

    // Complete world colour before resolving MSAA and running the bloom passes as one graph.
    Result<void> rendered;

    const auto setup = renderer::run_surface_setup([&] {
        const stats::Scope timing("Bloom", stats::kGpu);
        std::string error;

        // A failed preparation is reported below.
        if (!prepare(output.width(), output.height(), error)) {
            rendered = unexpected(Error{std::move(error)});
            return;
        }

        output.resolved();
        const auto recorded =
            renderer::run_surface_chain([&] { rendered = draw_pyramid(output, settings); });

        // A failed recording is reported below.
        if (!recorded) {
            rendered = unexpected(recorded.error());
        }
    });

    // A failure turns bloom off for the session.
    if (!setup || !rendered) {
        log::error("Bloom disabled: {}", setup ? rendered.error().message : setup.error().message);
        m_failed = true;
        return;
    }

    double texels = 0;

    // Count the texels drawn for the stats.
    for (int i = 0; i < m_count; ++i) {
        texels += double(m_levels[i].width()) * m_levels[i].height();
    }

    stats::gauge("Bloom levels", m_count);
    stats::gauge("Bloom working MiB", texels * 4 / (1024 * 1024));
}

}  // namespace openrac::enhanced
