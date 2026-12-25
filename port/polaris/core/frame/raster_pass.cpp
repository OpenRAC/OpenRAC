// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Implements raster_pass.h with the colour executor.
#include "polaris/core/frame/raster_pass.h"

#include <stdexcept>

#include "polaris/core/frame/colour_graph_backend.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer {
void raster_pass(
    std::string_view name,
    const RenderTarget& target,
    RasterInputs inputs,
    const std::function<void()>& record
) {
    // End deferred work before borrowing the callback's prepared state.
    const auto setup = [&] {
        const auto drawn = colour_pass(
            name,
            target,
            record,
            inputs.attachments,
            {.geometry = inputs.geometry,
             .raster_textures = inputs.textures,
             .bound_shader_reads = inputs.bound_shader_reads}
        );

        // A colour pass that fails stops the raster pass with its message.
        if (!drawn) {
            throw std::runtime_error(drawn.error().message);
        }
    };
    const auto result = run_surface_setup(std::cref(setup));

    // A setup that fails stops the raster pass with its message.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

Result<void> raster_reads(std::string_view name, RasterInputs inputs) {
    return gpu::limits().ordered_passes ? backend::prepare_raster_reads(name, inputs)
                                        : Result<void>{};
}

}  // namespace openrac::renderer
