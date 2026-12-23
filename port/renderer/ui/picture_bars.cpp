// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The blurred bars' code (picture_bars.h): where each bar is, and the copies that fill them.

#include "renderer/ui/picture_bars.h"

#include <algorithm>
#include <cmath>

#include "renderer/frame/colour_transfer.h"
#include "renderer/ui/backdrop_blur.h"

namespace openrac::renderer::ui::picture_bars {
namespace {

// The blur: soft enough that no shape is read in it, dark enough not to draw the eye.
constexpr float kDarkening = 0.6f;
// The seconds between two blurs: eased and this soft, more often shows no difference.
constexpr float kBlurSeconds = 1.0f / 30.0f;

// The bars' blur, and its picture for this frame. Only the render thread uses it.
struct State {
    backdrop_blur::Blur blur;
    backdrop_blur::Picture picture;
};

State& state() {
    static State s;

    return s;
}

// A stretch along one axis: where it begins and how long it is.
struct Span {
    int begin = 0;
    int length = 0;
};

// Returns the texels, of `texels`, that the window's pixels `to` show of a picture enlarged to
// `covered` pixels around `middle`: at least one, inside the picture.
Span texels_under(Span to, float middle, float covered, int texels) {
    const float first = middle - covered / 2.0f;
    const float scale = static_cast<float>(texels) / covered;
    const auto end = static_cast<float>(to.begin + to.length);

    const int a = std::clamp(
        static_cast<int>(std::lround((static_cast<float>(to.begin) - first) * scale)), 0, texels - 1
    );
    const int b = std::clamp(static_cast<int>(std::lround((end - first) * scale)), a + 1, texels);

    return {a, b - a};
}

}  // namespace

Bars around(
    const Rect& box, int window_width, int window_height, int picture_width, int picture_height
) {
    Bars bars;

    // No picture, or nothing to show it in, has no bars.
    if (box.width <= 0 || box.height <= 0 || picture_width <= 0 || picture_height <= 0) {
        return bars;
    }

    const float scale = std::max(
        static_cast<float>(window_width) / static_cast<float>(box.width),
        static_cast<float>(window_height) / static_cast<float>(box.height)
    );
    const int right = box.x + box.width;
    const int top = box.y + box.height;
    const std::array<Rect, 4> sides = {{
        {0, 0, box.x, window_height},
        {right, 0, window_width - right, window_height},
        {box.x, 0, box.width, box.y},
        {box.x, top, box.width, window_height - top},
    }};

    // Each side with room for a bar.
    for (const Rect& to : sides) {
        // The picture reaches the window's edge here.
        if (to.width <= 0 || to.height <= 0) {
            continue;
        }

        const Span across = texels_under(
            {to.x, to.width},
            static_cast<float>(box.x) + static_cast<float>(box.width) / 2.0f,
            static_cast<float>(box.width) * scale,
            picture_width
        );
        const Span up = texels_under(
            {to.y, to.height},
            static_cast<float>(box.y) + static_cast<float>(box.height) / 2.0f,
            static_cast<float>(box.height) * scale,
            picture_height
        );

        bars.bars.at(
            static_cast<std::size_t>(bars.count++)
        ) = {{across.begin, up.begin, across.length, up.length}, to};
    }

    return bars;
}

void prepare(const Shown& shown) {
    State& s = state();
    const Bars bars = around(shown.box, shown.window_width, shown.window_height, 1, 1);

    s.picture = {};

    // A picture that fills the window has no bars.
    if (bars.count == 0) {
        return;
    }

    backdrop_blur::SmallBlur how;

    how.every = kBlurSeconds;
    how.shade.top = kDarkening;
    how.shade.bottom = kDarkening;
    s.picture = s.blur.small_blur({shown.framebuffer, shown.width, shown.height}, how);
}

void draw(const Shown& shown) {
    const backdrop_blur::Picture& picture = state().picture;

    // No blur was made: the bars stay as the picture's copy cleared them.
    if (picture.texture == 0) {
        return;
    }

    const Bars bars =
        around(shown.box, shown.window_width, shown.window_height, picture.width, picture.height);

    // One copy a bar.
    for (int n = 0; n < bars.count; ++n) {
        const auto& [from, to] = bars.bars.at(static_cast<std::size_t>(n));
        // A picture whose first row is the top is read from the other end.
        const int y0 = shown.flip ? picture.height - from.y : from.y;
        const int y1 = shown.flip ? y0 - from.height : y0 + from.height;

        blit_colour(
            "picture bar",
            picture.framebuffer,
            0,
            {{from.x, y0},
             {from.x + from.width, y1},
             {to.x, to.y},
             {to.x + to.width, to.y + to.height},
             true}
        );
    }
}

void release() {
    state().blur.release();
    state().picture = {};
}

}  // namespace openrac::renderer::ui::picture_bars
