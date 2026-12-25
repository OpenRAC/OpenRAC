// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Colour graph entry points: preserved main attachments and descriptor-matched shader input
// visibility.
#include "polaris/core/frame/colour_graph.h"

#include <exception>

#include "polaris/core/frame/colour_graph_backend.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer {

Result<void> colour_pass(
    std::string_view name,
    const RenderTarget& target,
    const std::function<void()>& record,
    ColourAttachments attachments,
    ColourInputs inputs
) {
    // A missing callback cannot satisfy the attachment declaration.
    if (!record) {
        return unexpected(Error{"colour pass requires a callback"});
    }

    // Callback exceptions remain inside the renderer's Result boundary.
    try {
        // Each pass sees what the last one wrote without being told.
        if (!gpu::limits().ordered_passes) {
            record();
            return {};
        }

        return backend::record_colour(name, target, record, attachments, inputs);
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    } catch (...) {
        return unexpected(Error{"colour callback threw an unknown exception"});
    }
}

Result<void> graphics_shader_reads(std::string_view name) {
    // Import and recording failures stay inside this public renderer boundary.
    try {
        // Capture once at shared shader setup, never on each mesh or primitive draw.
        return gpu::limits().ordered_passes ? backend::prepare_colour_reads(name) : Result<void>{};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    } catch (...) {
        return unexpected(Error{"colour input preparation threw an unknown exception"});
    }
}
}  // namespace openrac::renderer
