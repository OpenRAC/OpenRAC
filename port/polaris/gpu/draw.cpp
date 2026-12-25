// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Opens a pass for a list of draws, with the textures they read as its inputs (draw.h).

#include "polaris/gpu/draw.h"

#include <algorithm>
#include <vector>

#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/renderer.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/stats.h"

namespace openrac::renderer::gpu {
namespace {

// Returns every texture `draws` read, once each.
std::vector<RasterTexture> inputs_of(std::span<const Draw> draws) {
    std::vector<RasterTexture> inputs;

    // The draws of a pass often share their textures.
    for (const Draw& draw : draws) {
        // A pass has a few textures, so a search of the list is enough.
        for (const unsigned texture : draw.textures) {
            // 0 stands for no texture.
            if (texture != 0
                && std::ranges::find(inputs, texture, &RasterTexture::name) == inputs.end()) {
                inputs.push_back({texture});
            }
        }
    }

    return inputs;
}

// Returns every buffer `draws` read, once each.
std::vector<RasterBuffer> buffers_of(std::span<const Draw> draws) {
    std::vector<RasterBuffer> buffers;

    // The draws of a pass mostly read one mesh.
    for (const Draw& draw : draws) {
        // The two buffers a draw can read.
        for (const Buffer* buffer : {draw.geometry.vertices, draw.geometry.indices}) {
            // Many draws read none.
            if (buffer != nullptr
                && std::ranges::find(buffers, buffer->id(), &RasterBuffer::name) == buffers.end()) {
                buffers.push_back({buffer->id(), buffer->size()});
            }
        }
    }

    return buffers;
}

// Returns what the pass does with its target's colour, depth and stencil.
ColourAttachments attachments_of(const PassDesc& pass, std::span<const Draw> draws) {
    // Whatever counts in the stencil tests depth as well.
    if (pass.stencil_area) {
        return ColourAttachments::ColourDepthStencil;
    }

    const bool reads =
        std::ranges::any_of(draws, [](const Draw& draw) { return draw.depth != Compare::Always; });
    const bool writes = std::ranges::any_of(draws, &Draw::depth_write);

    // The target's depth takes part only when a draw needs it.
    if (reads || writes) {
        return colour_with_depth(reads, writes);
    }

    return pass.contents == Contents::Replace ? ColourAttachments::ColourOverwrite
                                              : ColourAttachments::Colour;
}

}  // namespace

void draw_pass(const PassDesc& pass, std::span<const Draw> draws) {
    // A pass with no draws would only load and store its target.
    if (draws.empty()) {
        return;
    }

    const RenderTarget& target = pass.target;
    const std::vector<RasterTexture> inputs = inputs_of(draws);
    const std::vector<RasterBuffer> buffers = buffers_of(draws);
    const Rect viewport = pass.viewport.value_or(Rect{0, 0, target.width, target.height});

    // The overlay's counts of the frame.
    for (const Draw& draw : draws) {
        stats::count_bind(draw.program->id());
        stats::count_draw(triangles_of(draw.topology, draw.count));
    }

    raster_pass(pass.name, target, {buffers, inputs, attachments_of(pass, draws)}, [&] {
        // The count starts anew.
        if (pass.stencil_area) {
            backend().clear_stencil(target.framebuffer, *pass.stencil_area);
        }

        backend().record_draws(target.framebuffer, viewport, draws);
    });
}

void clear(
    const RenderTarget& target, const std::array<float, 4>& colour, std::optional<float> depth
) {
    backend().clear_whole(target.framebuffer, colour, depth);
}

}  // namespace openrac::renderer::gpu
