// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "game/common/frontend/photo_capture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "common/log.h"
#include "renderer/frame/colour_transfer.h"

namespace openrac::frontend {
namespace {

std::mutex g_mutex;
std::optional<PhotoCapture> g_capture;
renderer::FrameBuffer g_copy;  // the frame resolved to RGBA8, where the look is drawn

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
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    renderer::read_colour(g_copy.id(), width, height, pixels);
    // The crop: the bars cut off, OpenGL's rows turned top first.
    const auto edge = [](float share, int size) {
        return std::clamp(static_cast<int>(std::lround(share * static_cast<float>(size))), 0, size);
    };
    const int left = edge(shot.bars[0], width);
    const int right = width - edge(shot.bars[1], width);
    const int top = edge(shot.bars[2], height);
    const int bottom = height - edge(shot.bars[3], height);
    PhotoCapture capture;
    capture.serial = shot.serial;
    capture.width = std::max(1, right - left);
    capture.height = std::max(1, bottom - top);
    capture.rgba.resize(static_cast<std::size_t>(capture.width) * capture.height * 4);
    // Each kept row, from the top: GL's row `height - 1 - y`.
    for (int y = 0; y < capture.height; ++y) {
        const int from = height - 1 - (top + y);
        std::memcpy(
            capture.rgba.data() + static_cast<std::size_t>(y) * capture.width * 4,
            pixels.data() + (static_cast<std::size_t>(from) * width + left) * 4,
            static_cast<std::size_t>(capture.width) * 4
        );
    }
    // Opaque, as the window's photos are.
    for (std::size_t i = 3; i < capture.rgba.size(); i += 4) {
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
