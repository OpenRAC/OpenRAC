// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Colour transfers shared by UI, movie playback, and presentation.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "polaris/core/graph/command_buffer.h"

namespace openrac::renderer {

// Copies colour between framebuffers, using 0 for the window. Coordinates count from the
// bottom left. A clear in `region` defines the entire destination.
void blit_colour(unsigned source, unsigned destination, const graph::BlitRegion& region);

}  // namespace openrac::renderer
