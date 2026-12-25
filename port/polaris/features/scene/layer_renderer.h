// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws one layer of a level (level_renderer.h) in the renderer's bucket order.

#pragma once

#include <string_view>

#include "polaris/core/renderer.h"
#include "polaris/features/scene/level.h"
#include "polaris/features/scene/level_renderer.h"

namespace openrac::scene {

// One layer of a LevelScene, as a bucket of the renderer.
class LayerRenderer : public renderer::SurfaceRenderer {
public:
    // Draws `layer` of `scene`, which outlives it; for the sky layer, its `sky_shells`.
    LayerRenderer(LevelScene& scene, Layer layer, SkyShells sky_shells = SkyShells::All);

    void render(const renderer::FrameInput& input, renderer::RenderState& state) override;
    [[nodiscard]] Result<void> record_colour(
        const renderer::FrameInput& input, renderer::RenderState& state
    ) override;

    [[nodiscard]] renderer::AoLighting ao_lighting() const override {
        return m_scene.ao_lighting();
    }

    void render_depth(const renderer::FrameInput& input, renderer::RenderState& state) override;

    [[nodiscard]] bool batches_opaque_colour() const override {
        return m_layer != Layer::Sky && m_scene.batches_opaque_colour();
    }

    [[nodiscard]] bool opaque_colour_barrier() const override {
        return m_scene.colour_blend_barrier(m_layer);
    }

    [[nodiscard]] bool prepares_own_opaque_colour() const override;

    [[nodiscard]] bool prepares_colour_chain() const override;

    [[nodiscard]] std::span<const unsigned> opaque_colour_buffers(
        const renderer::FrameInput& input, const renderer::RenderState& state
    ) const override {
        return m_scene.opaque_colour_buffers(input, state);
    }

    void render_opaque_colour(
        unsigned phase, const renderer::FrameInput& input, renderer::RenderState& state
    ) override {
        state.opaque_colour_phase = static_cast<int>(phase);
        m_scene.draw_layer(m_layer, input, state);
        state.opaque_colour_phase = -1;
    }

    [[nodiscard]] bool enhanced_lighting_available() const override {
        return m_scene.level_lighting() != nullptr;
    }

    [[nodiscard]] bool needs_early_lighting(const renderer::FrameInput& input) const override {
        return m_layer == Layer::Terrain && m_scene.needs_early_lighting(input);
    }

    // Shadow callbacks retain their captures until the shared lighting plan executes.
    [[nodiscard]] bool prepares_surface_chain(
        const renderer::FrameInput&, const renderer::RenderState&
    ) const override {
        return renderer::render_opt::enabled(renderer::render_opt::Opt::ShadowFrameReuse);
    }

    void render_early_lighting(
        const renderer::SurfaceLightingInputs& surface,
        const renderer::FrameInput& input,
        renderer::RenderState& state
    ) override {
        m_scene.render_early_lighting(surface, input, state);
    }

    [[nodiscard]] bool owns_gpu_timing() const override { return true; }

private:
    LevelScene& m_scene;     // The scene drawn; not owned.
    Layer m_layer;           // The layer drawn.
    SkyShells m_sky_shells;  // The sky's shells drawn, for the sky layer.
};

}  // namespace openrac::scene
