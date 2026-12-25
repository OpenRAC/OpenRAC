// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Existing water shader setup and dispatch recording; graph scheduling lives in water_simulation_graph.cpp.

#include <array>
#include <stdexcept>

#include "common/log.h"
#include "common/stats.h"
#include "polaris/enhanced/renderer/water_graph.h"
#include "polaris/enhanced/renderer/water_internal.h"
#include "polaris/features/scene/level_renderer.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"

namespace openrac::enhanced::water_detail {

void Water::update_lighting(const renderer::FrameInput& input) {
    m_light.use();
    // A sampler that nothing sets reads the first place, which must not hold another pass's texture.
    renderer::gpu::use_texture(0, 0);
    m_scene.bind_surface_lighting(m_light, input.camera);
    m_light.set("water_coast", 12);
    m_light.set("water_bodies", 11);
    m_light.set("water_body_count", int(m_bodies.size() / 5));
    m_light.set("water_light_count", int(m_light_count));
    renderer::gpu::use_texels(12, m_buffers[kCoast]);
    renderer::gpu::use_texels(11, m_buffers[kBodies]);
    renderer::gpu::use_storage(4, m_buffers[kLighting]);
    const std::array uses{WaterBufferUse{
        m_buffers[kLighting].buffer(), m_light_count * sizeof(Texel), renderer::graph::Access::Write
    }};
    // Inputs are captured after surface lighting has bound the current probe/shadow resources.
    const auto result = water_compute_pass(
        "water lighting cache",
        uses,
        [&] { renderer::gpu::dispatch((m_light_count + 63) / 64, 1); },
        ComputeInputs::WithReadOnlyStorage
    );

    // Incomplete water outputs cannot be published to later shader consumers.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

void Water::prepare_window(const SimulationUpdate& update) {
    m_window_prepare.use();
    renderer::gpu::use_storage(0, m_buffers[kStateA]);
    renderer::gpu::use_storage(1, m_buffers[kStateB]);
    m_window_prepare.set("initialize_history", update.reset ? 1 : 0);
    m_window_prepare.set("previous_window", float(m_cached_origin[0]), float(m_cached_origin[1]));
    m_window_prepare.set("water_current_scale", m_debug.current_scale);
    m_window_prepare.set("water_body_count", int(m_bodies.size() / 5));
    m_window_prepare.set("water_sim_height", m_sim_height);
    m_window_prepare.set("ocean_depth", m_ocean_spectra[0] ? m_ocean_depth : 0.f);
    m_window_prepare.set("ocean_dry_count", m_ocean_dry_count);

    // The open ocean accepts optional exclusion rectangles from the level profile.
    if (m_ocean_dry_count) {
        m_window_prepare.set(
            "ocean_dry[0]",
            std::span<const Texel>(m_ocean_dry_regions)
                .first(static_cast<std::size_t>(m_ocean_dry_count))
        );
    }

    renderer::gpu::use_storage(2, m_buffers[kCoast]);
    renderer::gpu::use_storage(3, m_buffers[kBodies]);
    renderer::gpu::use_storage(6, m_buffers[kHydraulics]);
    m_window_prepare.set(
        "window_config",
        float(update.window[0]),
        float(update.window[1]),
        float(kWindowSize),
        float(m_sim_body)
    );
    renderer::gpu::dispatch((kWindowCells + 63) / 64, 1);
    m_cached_body = m_sim_body;
    m_cached_height = m_sim_height;
    m_cached_origin = update.window;
}

void Water::configure_wave_steps(const SimulationUpdate& update) {
    m_step.use();
    renderer::gpu::use_storage(2, m_buffers[kCoast]);
    renderer::gpu::use_storage(3, m_buffers[kBodies]);
    m_step.set(
        "water_physics",
        m_debug.current_scale,
        m_debug.friction,
        m_debug.outlet_damping,
        m_debug.interaction_radius * m_debug.interaction_radius
    );
    m_step.set("displacement_limit", m_debug.displacement_limit);
    m_step.set("transport_reference", 0);
    m_step.set("wake_strength", .9f);
    m_step.set("cell_count", int(kWindowCells));
    m_step.set("local_window", 1);
    m_step.set("water_dt", 1.f / 240.f);
    m_step.set(
        "window_config",
        float(update.window[0]),
        float(update.window[1]),
        float(kWindowSize),
        float(m_sim_body)
    );
    m_step.set("previous_window", float(m_window_origin[0]), float(m_window_origin[1]));
    m_step.set("atlas_width", int(m_atlas_width));
    m_step.set("water_atlas[0]", std::span<const Texel>(m_atlas));
    renderer::gpu::use_storage(5, m_buffers[kRenderPixels]);
    renderer::gpu::use_storage(6, m_buffers[kHydraulics]);
    configure_wave_interactions(update);
}

void Water::configure_wave_interactions(const SimulationUpdate& update) {
    m_step.set("previous_hero", m_hero[0], m_hero[1], m_hero[2]);

    // Preserve the original hand ordering for both previous and current contact parameters.
    for (unsigned hand = 0; hand < update.hand_impulses.size(); ++hand) {
        const auto point = m_hands[hand].value_or(renderer::Vec3{});

        m_step.set(
            hand == 0 ? "previous_hands[0]" : "previous_hands[1]", point[0], point[1], point[2]
        );
    }

    // Empty impulse spans must not supply an invalid first-element upload pointer.
    if (!update.impulse_starts.empty()) {
        m_step.set("impulse_starts[0]", update.impulse_starts);
        m_step.set("impulse_ends[0]", update.impulse_ends);
    }
}

void Water::record_wave_step(const SimulationUpdate& update, unsigned step) {
    m_step.use();
    renderer::gpu::use_storage(0, m_buffers[m_current]);
    renderer::gpu::use_storage(1, m_buffers[1 - m_current]);
    m_step.set("reset_waves", update.reset && step == 0 ? 1 : 0);
    // A fresh window clears in substep zero; kick it after that clear, exactly once.
    m_step.set(
        "impulse_count", step == (update.reset ? 1u : 0u) ? int(update.impulse_starts.size()) : 0
    );
    m_step.set(
        "hero", update.hero[0], update.hero[1], update.hero[2], step == 0 ? update.impulse : 0.f
    );
    m_step.set(
        "hand_count",
        step == 0 && (update.hand_impulses[0] > 0 || update.hand_impulses[1] > 0) ? 2 : 0
    );

    // Preserve the original hand ordering for both previous and current contact parameters.
    for (unsigned hand = 0; hand < update.hand_impulses.size(); ++hand) {
        const auto point = update.input.water_hands[hand].value_or(renderer::Vec3{});

        m_step.set(
            hand == 0 ? "hands[0]" : "hands[1]",
            point[0],
            point[1],
            point[2],
            update.hand_impulses[hand]
        );
    }

    renderer::gpu::dispatch((kWindowCells + 63) / 64, 1);
    m_step.set("previous_window", float(update.window[0]), float(update.window[1]));
    m_current = 1 - m_current;
}

bool Water::simulate(const SimulationUpdate& update) {
    const stats::Scope timer("water simulation", stats::kGpu);
    constexpr std::uint64_t kWindowBytes = kWindowCells * sizeof(Texel);

    const std::array<std::uint64_t, kBufferCount> bytes{
        kWindowBytes,
        kWindowBytes,
        m_coast.size() * sizeof(Texel),
        m_bodies.size() * sizeof(Texel),
        0,
        kWindowBytes,
        m_hydraulics.size() * sizeof(Texel),
        kWindowBytes,
        kWindowBytes
    };

    // Importable storage must be stable before graph compilation, not allocated lazily inside callbacks.
    for (unsigned index = 0; index < kBufferCount; ++index) {
        // Unused lighting storage belongs to its separate compute pass.
        if (bytes[index]) {
            renderer::gpu::use_storage(index, m_buffers[index]);
        }
    }

    const bool window_changed = m_cached_body != m_sim_body || m_cached_origin != update.window
                                || m_cached_height != m_sim_height;
    configure_wave_steps(update);
    std::array<unsigned, kBufferCount> buffers{};

    std::ranges::transform(m_buffers, buffers.begin(), &renderer::gpu::TexelBuffer::buffer);
    const SimulationResources resources{buffers, bytes, m_maps[0].id(), kWindowSize};
    const SimulationPlan plan{m_current, update.steps * 4, window_changed, update.reset};

    // All callbacks finish before the borrowed frame input and impulse spans leave prepare_frame().
    const auto result =
        water_simulation_passes(resources, plan, [&](SimulationPhase phase, unsigned index) {
            // Window preparation must precede the first shader read of its new metadata.
            if (phase == SimulationPhase::Window) {
                prepare_window(update);
            } else {
                record_wave_step(update, index);
            }
        });

    // Incomplete water outputs cannot be published to later shader consumers.
    if (!result) {
        log::warn("water simulation unavailable: {}", result.error().message);
        return false;
    }

    return true;
}
}  // namespace openrac::enhanced::water_detail
