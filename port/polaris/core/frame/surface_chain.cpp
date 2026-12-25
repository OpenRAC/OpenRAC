// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements surface_chain.h's renderer-owned facade.
#include "polaris/core/frame/surface_chain.h"

#include <exception>

#include "polaris/core/renderer.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer {
bool collecting_surface_chain() {
    return gpu::limits().ordered_passes && backend::collecting_surface_chain();
}

SurfaceDepthScratch lease_surface_depth(unsigned source, std::array<int, 2> size) {
    return gpu::limits().ordered_passes ? backend::lease_surface_depth(source, size)
                                        : SurfaceDepthScratch{};
}

SurfaceRefractionScratch lease_surface_refraction(
    unsigned source, std::array<int, 2> size, bool with_colour
) {
    return gpu::limits().ordered_passes
               ? backend::lease_surface_refraction(source, size, with_colour)
               : SurfaceRefractionScratch{};
}

Result<void> run_surface_chain(const std::function<void()>& prepare, std::source_location site) {
    // An absent preparation callback cannot define the shared plan.
    if (!prepare) {
        return unexpected(Error{"surface chain requires preparation"});
    }

    // Preparation and recording failures stay inside this synchronous renderer boundary.
    try {
        // The passes run as they are prepared.
        if (!gpu::limits().ordered_passes) {
            prepare();
            return {};
        }

        return backend::run_surface_chain(prepare, site);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    } catch (...) {
        return unexpected(Error{"unknown surface chain failure"});
    }
}

Result<bool> queue_surface_copy(
    unsigned source, unsigned destination, std::array<int, 2> size, SurfaceCopy aspect
) {
    return gpu::limits().ordered_passes
               ? backend::queue_surface_copy(source, destination, size, aspect)
               : Result<bool>{false};
}

Result<void> run_surface_setup(const std::function<void()>& prepare) {
    // An absent setup callback cannot establish a valid preparation boundary.
    if (!prepare) {
        return unexpected(Error{"surface setup requires a callback"});
    }

    // Synchronous provider failures follow the same boundary as deferred preparation.
    try {
        // No pass is held back that the setup would have to end.
        if (!gpu::limits().ordered_passes) {
            prepare();
            return {};
        }

        return backend::run_surface_setup(prepare);
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    } catch (...) {
        return unexpected(Error{"unknown surface setup failure"});
    }
}

bool Renderer::can_prepare_surface_chain(const FrameInput& input, const RenderState& state) const {
    // A light selection that draws or reads back uses separate scoped graphs.
    if (!gpu::limits().ordered_passes || !m_ambient_occlusion
        || !m_ambient_occlusion->prepares_surface_chain()
        || (input.passes.light_selection.run && !input.passes.light_selection.prepares)) {
        return false;
    }

    // Every early provider must prepare stable shadow and lighting declarations before execution.
    for (const auto& renderer : m_renderers) {
        SurfaceRenderer* surface = renderer->surface();

        // One unsupported provider prevents retaining the complete chain.
        if (renderer->enabled && surface != nullptr && surface->needs_early_lighting(input)
            && !surface->prepares_surface_chain(input, state)) {
            return false;
        }
    }

    return true;
}
}  // namespace openrac::renderer
