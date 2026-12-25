// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds a recorded 2D frame for the renderer tests: the quads, images and commands a game's host
// code records, in order. Synthetic data only.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "gs_words.h"
#include "polaris/core/frame/frame_record.h"
#include "polaris/features/direct/ui_painter.h"

namespace openrac::test {

// The screen's top left corner in the games' coordinates (12.4): its middle is at 2048.
inline constexpr std::int32_t kScreenLeft = (2048 - 256) * 16;
inline constexpr std::int32_t kScreenTop = (2048 - 224) * 16;

// A place in the picture's pixels.
struct Point {
    double x, y;
};

// Returns the 12.4 coordinate of pixel `at` from `origin`.
inline std::uint32_t fixed(double at, std::int32_t origin) {
    return static_cast<std::uint32_t>(origin + static_cast<std::int32_t>(at * 16.0));
}

// Returns a flat unblended rectangle between two corners of the 512 x 448 picture, of `rgba` at
// depth `z`, over whatever is there.
inline renderer::UiQuad flat_rect(
    Point from, Point to, std::uint32_t rgba = 0x80000000u, std::uint32_t z = 0
) {
    renderer::UiQuad q;

    // The corners in strip order.
    for (int i = 0; i < 4; ++i) {
        q.x[i] = fixed((i & 1) == 0 ? from.x : to.x, kScreenLeft);
        q.y[i] = fixed(i < 2 ? from.y : to.y, kScreenTop);
    }

    q.origin[0] = kScreenLeft;
    q.origin[1] = kScreenTop;
    q.rgba = rgba;
    q.z = z;
    q.flags = renderer::kUiSprite | renderer::kUiFlat | renderer::kUiOpaque;
    q.state.depth.enabled = false;
    q.state.depth_write = true;

    return q;
}

// Returns the rectangle `q` drawn with the texture `tex0`, whose texels run from (0, 0) to `to`.
inline renderer::UiQuad textured(renderer::UiQuad q, std::uint64_t tex0, Point to) {
    // The corners in strip order.
    for (int i = 0; i < 4; ++i) {
        q.u[i] = (i & 1) == 0 ? 0 : static_cast<std::uint32_t>(to.x * 16.0);
        q.v[i] = i < 2 ? 0 : static_cast<std::uint32_t>(to.y * 16.0);
    }

    q.tex0 = tex0;
    q.flags &= ~renderer::kUiFlat;

    return q;
}

// Returns `q` as a strip of two triangles instead of a rectangle.
inline renderer::UiQuad strip(renderer::UiQuad q) {
    q.flags &= ~renderer::kUiSprite;

    return q;
}

// Returns `q` blended by `blend`.
inline renderer::UiQuad blended(
    renderer::UiQuad q, renderer::Blend blend = renderer::Blend::of(renderer::BlendMode::Mix)
) {
    q.flags &= ~renderer::kUiOpaque;
    q.state.blend = blend;

    return q;
}

// A recorded frame, built a command at a time.
class UiFrame {
public:
    renderer::FrameRecording recording;          // The commands and their records.
    std::vector<renderer::FrameSplice> splices;  // The commands, in order.

    // Appends `c`.
    void add(const renderer::FrameCommand& c) {
        splices.push_back({0, static_cast<std::uint32_t>(recording.commands.size())});
        recording.commands.push_back(c);
    }

    // Appends a command of kind `op`, with its `index` and `value`.
    void command(renderer::FrameOp op, std::uint32_t index = 0, std::uint64_t value = 0) {
        renderer::FrameCommand c;

        c.op = op;
        c.index = index;
        c.value = value;
        add(c);
    }

    // Appends a quad.
    void quad(const renderer::UiQuad& q) {
        recording.ui_quads.push_back(q);
        command(
            renderer::FrameOp::UiQuad, static_cast<std::uint32_t>(recording.ui_quads.size() - 1)
        );
    }

    // Appends an item.
    void item(const renderer::UiItem& i) {
        recording.ui_items.push_back(i);
        command(
            renderer::FrameOp::UiItem, static_cast<std::uint32_t>(recording.ui_items.size() - 1)
        );
    }

    // Appends an image of `width` x `height` texels in `format`, 32 bits each unless it is given, put
    // at `block`.
    void image(
        std::uint32_t block,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t> data,
        std::uint8_t format = gs::kPsmct32
    ) {
        constexpr std::uint32_t kBufferUnit = 64;  // A buffer's width is counted in 64 texels.
        renderer::ImageUpload image;

        image.dbp = block;
        image.dbw = (width + kBufferUnit - 1) / kBufferUnit;
        image.dpsm = format;
        image.width = width;
        image.height = height;
        image.data = std::move(data);
        recording.uploads.push_back(std::move(image));
        command(
            renderer::FrameOp::Upload, static_cast<std::uint32_t>(recording.uploads.size() - 1)
        );
    }

    // Opens panel `id` of `width` x `height` pixels, sampled at `block`.
    void panel(std::uint32_t id, int width, int height, std::uint32_t block = 0) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::TargetBegin;
        c.index = id;
        c.width = static_cast<std::uint16_t>(width);
        c.height = static_cast<std::uint16_t>(height);
        c.block = block;
        add(c);
    }

    // Cuts what follows to `rect` of a screen `screen_height` lines high.
    void scissor(const std::array<float, 4>& rect, float screen_height = 448.0f) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::Scissor;
        c.whole = false;
        c.rect = rect;
        c.screen_height = screen_height;
        add(c);
    }

    // Runs the frame's commands with `painter`.
    void paint(renderer::UiPainter& painter) const { painter.run(recording, splices); }
};

}  // namespace openrac::test
