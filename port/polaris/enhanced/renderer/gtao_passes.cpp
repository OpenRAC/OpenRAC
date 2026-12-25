// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GTAO pass recording; graph declarations and depth hierarchy scheduling keep shader work unchanged.

#include <algorithm>

#include "common/stats.h"
#include "polaris/backends/vulkan/vk.h"
#include "polaris/core/renderer.h"
#include "polaris/enhanced/renderer/gtao.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"

namespace openrac::renderer {
bool Gtao::execute(
    const FrameInput& input, const RenderTarget& target, bool apply_to_colour, bool evaluate_only
) {
    const bool hi_z = input.gtao_settings.hi_z && m_hi_z.prepare(target.width, target.height);

    // Vulkan plans all GTAO resource dependencies.
    if (vk::active()) {
        return execute_graph(input, target, apply_to_colour, evaluate_only, hi_z);
    }

    // Reference barriers also order disjoint levels of the shared hierarchy allocation.
    const auto mip_count = hi_z ? m_hi_z.sampled_levels().size() : 0;

    // Build each Hi-Z level from the one before, with a barrier between.
    for (unsigned level = 0; level < mip_count; ++level) {
        renderer::gpu::finish_writes();
        m_hi_z.build_level(m_sampled_depth, level);
    }

    renderer::gpu::finish_writes();
    evaluate(input, target, hi_z);
    renderer::gpu::finish_writes();

    // Early lighting consumes packed horizons directly and supplies its own filtering.
    if (!evaluate_only) {
        filter(input, target, apply_to_colour);
    }

    return true;
}

void Gtao::evaluate(const FrameInput& input, const RenderTarget& target, bool hi_z) {
    const auto& options = input.gtao_settings;
    const Mat4& p = input.camera.projection;
    const int scale = options.half_resolution ? 2 : 1;
    const stats::Scope horizons("GTAO horizons", stats::kGpu);
    const unsigned variant = m_program + (options.hi_z ? kProgramVariants : 0u);
    const bool low = options.quality == GtaoQuality::Low;

    const Shader& evaluate = options.quality == GtaoQuality::Quality
                                 ? m_evaluate[variant]
                                 : m_evaluate_performance[variant];
    evaluate.use();
    m_hi_z.bind(evaluate, hi_z);
    evaluate.set("surface_normals", 2);
    evaluate.set("surface_normals_enabled", target.normal_texture != 0 ? 1 : 0);
    evaluate.set("tex_T0", 0);
    evaluate.set("projection", p);
    evaluate.set("radius", std::clamp(options.radius, 0.05f, 8.0f));
    evaluate.set("evaluation_scale", scale);
    // Low searches fewer directions with fewer samples, whatever the advanced sliders say.
    evaluate.set(
        "slice_count",
        low ? std::min(options.slices, kGtaoLowSlices) : std::clamp(options.slices, 1, 12)
    );
    evaluate.set("step_count", low ? kGtaoLowSteps : std::clamp(options.steps, 4, 24));
    renderer::gpu::dispatch(unsigned((m_ao_width + 7) / 8), unsigned((m_ao_height + 7) / 8));
}

void Gtao::filter(const FrameInput& input, const RenderTarget& target, bool apply_to_colour) {
    const auto& options = input.gtao_settings;
    const Mat4& p = input.camera.projection;
    const int scale = options.half_resolution ? 2 : 1;

    renderer::gpu::use_texels(1, m_ao);
    renderer::gpu::set_target(
        apply_to_colour ? target.framebuffer : m_visibility.id(),
        {.width = target.width, .height = target.height}
    );
    {
        const stats::Scope filter("GTAO filter", stats::kGpu);
        auto& composite = m_composite[m_program];
        composite.use();
        composite.set("surface_normals", 2);
        composite.set("surface_normals_enabled", target.normal_texture != 0 ? 1 : 0);
        composite.set("projection", p);
        composite.set("evaluation_scale", scale);
        composite.set("strength", std::clamp(options.strength, 0.0f, 3.0f));

        renderer::gpu::DrawState how{};

        // Legacy colour compositing multiplies existing illumination, as prelit paths do not expose
        // separate indirect illumination; visibility targets overwrite it.
        if (apply_to_colour) {
            how.blend = {
                .source = renderer::gpu::Factor::Zero,
                .target = renderer::gpu::Factor::SourceColour,
                .source_alpha = renderer::gpu::Factor::Zero,
                .target_alpha = renderer::gpu::Factor::One,
            };
        }

        renderer::gpu::set_draw_state(how);
        renderer::gpu::draw_screen();
    }
}

}  // namespace openrac::renderer
