// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's sized photos (Full HD, 4K, ...): the world drawn at the size the photo needs for
// one frame, then read from the frame itself (not the window), the look put on it at that size
// and the photo cut from its middle. The render worker takes it; the window thread writes it.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/features/effects/photo_dof.h"
#include "polaris/features/ui/photo_look.h"

namespace openrac::frontend {

// What a sized photo is to be: its look, its size in pixels (cut from the frame's middle), and a
// number for each photo.
struct PhotoShot {
    renderer::ui::photo_look::Look look;  // The look put on the frame.
    std::array<int, 2> size{};            // Width and height in pixels.
    std::uint64_t serial = 0;             // The photo's number, which its capture carries back.
};

// A large photo read back: RGBA, top row first.
struct PhotoCapture {
    std::uint64_t serial = 0;        // The number of the PhotoShot it was taken for.
    int width = 0;                   // Width in pixels.
    int height = 0;                  // Height in pixels.
    std::vector<std::uint8_t> rgba;  // 4 bytes a pixel, opaque.
};

// On the render worker, with the frame just drawn: reads `frame` through `shot`'s look and crop
// and keeps the result for take_photo_capture.
void capture_photo(const renderer::FrameBuffer& frame, const PhotoShot& shot);

// On the window thread: the large photo taken since the last call, if any.
std::optional<PhotoCapture> take_photo_capture();

// Frees photo mode's targets, with the context current: the copy the capture draws in and the
// depth blur's.
void release_photo_targets(renderer::PhotoDof& depth_blur);

}  // namespace openrac::frontend
