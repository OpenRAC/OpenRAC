// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A part of a picture.

#pragma once

namespace openrac::renderer::gpu {

// A rectangle in pixels. Of a target it is measured from the bottom left corner.
struct Rect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    // Returns whether both are the same part.
    bool operator==(const Rect&) const = default;
};

}  // namespace openrac::renderer::gpu
