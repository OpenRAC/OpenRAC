// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Copies of colour between framebuffers, letterboxed or not.
#include "polaris/core/frame/colour_transfer.h"

#include "polaris/gpu/target.h"

namespace openrac::renderer {

void blit_colour(unsigned source, unsigned destination, const graph::BlitRegion& region) {
    // Letterboxing clears the whole output, including areas outside the copied rectangle.
    if (region.clear) {
        gpu::set_framebuffer(destination);
        gpu::keep_inside(std::nullopt);
        gpu::clear({.colour = region.clear});
    }

    const auto area = [](const std::array<int, 2>& begin, const std::array<int, 2>& end) {
        return gpu::Rect{begin[0], begin[1], end[0] - begin[0], end[1] - begin[1]};
    };

    // The copy declares real attachment ranges and can defer the window copy to acquisition.
    gpu::copy(
        {.from = source,
         .to = destination,
         .source = area(region.source_begin, region.source_end),
         .place = area(region.destination_begin, region.destination_end),
         .smooth = region.linear}
    );
    // Later rendering and screenshot callers do not depend on this copy.
    gpu::set_framebuffer(0);
}

}  // namespace openrac::renderer
