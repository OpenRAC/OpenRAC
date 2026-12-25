// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The colour graph's refraction snapshot: native copies/resolves followed by sampled background
// exports.
#include <exception>

#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/frame/colour_graph_backend.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/device.h"

namespace openrac::renderer {
Result<void> colour_snapshot(
    const RenderTarget& source,
    unsigned destination,
    int samples,
    const std::function<void(bool)>& record,
    SnapshotAttachments attachments
) {
    // These are complete same-size snapshots, never partial/scaled copies or missing callbacks.
    if (!record || source.width <= 0 || source.height <= 0 || samples < 1) {
        return unexpected(Error{"invalid refraction snapshot inputs"});
    }

    // Recording and its callbacks report errors through the same renderer boundary.
    try {
        if (gpu::limits().ordered_passes) {
            return backend::record_colour_snapshot(
                source.framebuffer, destination, samples, record, attachments
            );
        }

        // The colour, unless only the depth is asked for.
        if (attachments != SnapshotAttachments::Depth) {
            record(false);
        }

        // The depth, unless only the colour is asked for.
        if (attachments != SnapshotAttachments::Colour) {
            record(true);
        }

        return {};
    } catch (const std::exception& failure) {
        return unexpected(Error{failure.what()});
    } catch (...) {
        return unexpected(Error{"refraction snapshot callback threw an unknown exception"});
    }
}
}  // namespace openrac::renderer
