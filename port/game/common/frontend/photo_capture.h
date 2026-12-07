// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's large photos: the world drawn at two to four times the window's size for one
// frame, then read from the frame itself (not the window), the look put on it at that size and
// its crop cut out. The render worker takes it; the window thread writes it.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "renderer/effects/photo_dof.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/ui/photo_look.h"

namespace openrac::frontend {

// What a large photo is to be: its look and its crop's bars (left, right, top, bottom, shares of
// the picture), and a number for each photo.
struct PhotoShot {
    renderer::ui::photo_look::Look look;
    std::array<float, 4> bars{};
    std::uint64_t serial = 0;
};

// A large photo read back: RGBA, top row first.
struct PhotoCapture {
    std::uint64_t serial = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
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
