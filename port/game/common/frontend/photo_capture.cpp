// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's sized photos (photo_capture.h): the render worker reads one and hands it, under a
// lock, to the window thread.

#include "game/common/frontend/photo_capture.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

#include "common/log.h"
#include "polaris/gpu/framebuffer.h"

namespace openrac::frontend {
namespace {

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): capture_photo and its takers are free functions that carry no state pointer (11.4)

// Guards g_capture: the render worker fills it, the window thread takes it.
std::mutex g_mutex;

// The photo taken and not yet taken away. Guarded by g_mutex.
std::optional<PhotoCapture> g_capture;

// Render worker only, with the context current.
renderer::FrameBuffer g_copy;  // the frame resolved to RGBA8, where the look is drawn

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

void capture_photo(const renderer::FrameBuffer& frame, const PhotoShot& shot) {
    const int width = frame.width();
    const int height = frame.height();
    std::string error;

    // No picture, or no copy to draw it in.
    if (width <= 0 || height <= 0
        || ((g_copy.width() != width || g_copy.height() != height)
            && !g_copy.create_colour(width, height, error))) {
        log::error("photo mode: the large photo could not be taken: {}", error);
        return;
    }

    frame.blit_to(g_copy.id(), width, height);
    renderer::ui::photo_look::apply_to(g_copy.id(), width, height, 0, 0, width, height, shot.look);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);  // RGBA

    renderer::gpu::read(
        g_copy.id(), {.width = width, .height = height}, std::as_writable_bytes(std::span(pixels))
    );
    // The photo: its size from the frame's middle (never more than the frame), OpenGL's rows
    // turned top first.
    PhotoCapture capture;

    capture.serial = shot.serial;
    capture.width = std::clamp(shot.size[0], 1, width);
    capture.height = std::clamp(shot.size[1], 1, height);
    const int left = (width - capture.width) / 2;
    const int top = (height - capture.height) / 2;

    capture.rgba.resize(static_cast<std::size_t>(capture.width) * capture.height * 4);

    // Each kept row, from the top: OpenGL's row `height - 1 - y`.
    for (int y = 0; y < capture.height; ++y) {
        const int from = height - 1 - (top + y);

        std::memcpy(
            capture.rgba.data() + static_cast<std::size_t>(y) * capture.width * 4,
            pixels.data() + (static_cast<std::size_t>(from) * width + left) * 4,
            static_cast<std::size_t>(capture.width) * 4
        );
    }

    // Opaque, as the window's photos are.
    for (std::size_t i = 3; i < capture.rgba.size(); i += 4) {  // byte 3 of each pixel: alpha
        capture.rgba[i] = 0xFF;
    }

    const std::scoped_lock lock(g_mutex);

    g_capture = std::move(capture);
}

std::optional<PhotoCapture> take_photo_capture() {
    const std::scoped_lock lock(g_mutex);

    return std::exchange(g_capture, std::nullopt);
}

void release_photo_targets(renderer::PhotoDof& depth_blur) {
    g_copy.release();
    depth_blur.release();
}

}  // namespace openrac::frontend
