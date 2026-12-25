// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One layer of a level as a bucket of the renderer (layer_renderer.h).

#include "polaris/features/scene/layer_renderer.h"

#include <exception>

#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/features/scene/level_layer_internal.h"
#include "polaris/features/scene/level_renderer_internal.h"

namespace openrac::scene {

using renderer::Bucket;
using namespace render_detail;

namespace {
// Returns the renderer bucket a layer draws in; animated instances draw with the mobys.
Bucket bucket_of(Layer layer) {
    // Each layer has its own bucket, but animated instances go in the mobys'.
    switch (layer) {
        case Layer::Sky:
            return Bucket::Sky;
        case Layer::Terrain:
            return Bucket::Terrain;
        case Layer::Ties:
            return Bucket::Ties;
        case Layer::Shrubs:
            return Bucket::Shrubs;
        case Layer::Animated:
        case Layer::Mobys:
        case Layer::Count:
            return Bucket::Mobys;
    }

    return Bucket::Mobys;
}
}  // namespace

LayerRenderer::LayerRenderer(LevelScene& scene, Layer layer, SkyShells sky_shells)
    : SurfaceRenderer(layer_name(layer), bucket_of(layer)),
      m_scene(scene),
      m_layer(layer),
      m_sky_shells(sky_shells) {}

bool LayerRenderer::prepares_colour_chain() const {
    return m_layer != Layer::Sky && renderer::enhanced_rendering_available();
}

bool LayerRenderer::prepares_own_opaque_colour() const {
    return prepares_scenery_colour(m_layer) || prepares_moby_colour(m_layer);
}

Result<void> LayerRenderer::record_colour(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    // Layers that prepare their own opaque colour draw inside a surface setup.
    if (prepares_own_opaque_colour()) {
        return renderer::run_surface_setup([&] { render(input, state); });
    }

    // Sky and classic layers declare their own prepared reads. Other enhanced layers keep the outer scope.
    if (m_layer != Layer::Sky && renderer::enhanced_rendering_available()) {
        return BucketRenderer::record_colour(input, state);
    }

    // A draw that fails throws; its message becomes the error.
    try {
        render(input, state);
        return {};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    }
}

void LayerRenderer::render(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The animated layer's instances are posed for the frame's time before they draw.
    if (m_layer == Layer::Animated) {
        m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
    }

    // The sky draws only its part of the shells; the other layers draw whole.
    if (m_layer == Layer::Sky) {
        m_scene.draw_sky(input, state, m_sky_shells);
    } else {
        m_scene.draw_layer(m_layer, input, state);
    }

    // The mobys' debug views draw after them.
    if (m_layer == Layer::Mobys) {
        m_scene.draw_probe_spheres(input, state);
        m_scene.draw_culling_debug(input, state);
    }
}

void LayerRenderer::render_depth(const renderer::FrameInput& input, renderer::RenderState& state) {
    // The sky draws no depth.
    if (m_layer != Layer::Sky) {
        // The animated layer's instances are posed for the frame's time before they draw.
        if (m_layer == Layer::Animated) {
            m_scene.set_instances(m_layer, m_scene.animated_instances(input.seconds));
        }

        m_scene.draw_layer(m_layer, input, state);
    }
}

}  // namespace openrac::scene
