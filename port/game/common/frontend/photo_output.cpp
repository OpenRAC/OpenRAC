// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What photo mode's Enter saves (photo_output.h): the arithmetic of the photo's and the frame's
// sizes, and the bars a shape cuts off.

#include "game/common/frontend/photo_output.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>

namespace openrac::frontend::photo_output {
namespace {

// `v` rounded to whole pixels, at least one.
int whole(double v) {
    return std::max(1, static_cast<int>(std::lround(v)));
}

// The kShapes entry for `shape`, held to the table.
const Shape& shape_at(int shape) {
    return kShapes[static_cast<std::size_t>(
        std::clamp(shape, 0, static_cast<int>(kShapes.size()) - 1)
    )];
}

// Returns the plan for the window's own size: the picture of `box_width` x `box_height` (whose
// aspect is `box_aspect`) cut to `aspect`.
Plan window_plan(double aspect, double box_aspect, int box_width, int box_height) {
    Plan out;

    // Narrower than the picture: its full height; wider: its full width.
    if (aspect < box_aspect) {
        out.width = std::min(box_width, whole(box_height * aspect));
        out.height = box_height;
    } else {
        out.width = box_width;
        out.height = std::min(box_height, whole(box_width / aspect));
    }

    return out;
}

}  // namespace

const Format& format_at(int format) {
    return kFormats[static_cast<std::size_t>(
        std::clamp(format, 0, static_cast<int>(kFormats.size()) - 1)
    )];
}

float shape_aspect(int shape, int box_width, int box_height) {
    const float own = shape_at(shape).aspect;

    // The picture's own shape.
    if (own <= 0.0f) {
        return static_cast<float>(std::max(box_width, 1))
               / static_cast<float>(std::max(box_height, 1));
    }

    return own;
}

Plan plan(int size, int shape, int box_width, int box_height, const Limits& limits) {
    Plan out;

    // No picture yet (a minimized window).
    if (box_width <= 0 || box_height <= 0) {
        return out;
    }

    const double aspect = shape_aspect(shape, box_width, box_height);
    const double box_aspect = static_cast<double>(box_width) / box_height;

    const int side =
        kSizes[static_cast<std::size_t>(std::clamp(size, 0, static_cast<int>(kSizes.size()) - 1))]
            .short_side;

    // The window's size: the picture's own pixels, cut to the shape.
    if (side <= 0) {
        return window_plan(aspect, box_aspect, box_width, box_height);
    }

    // The short side is the size's number: the height of a wide photo, the width of a tall one.
    double width = whole(aspect >= 1.0 ? side * aspect : side);
    double height = whole(aspect >= 1.0 ? side : side / aspect);

    // The frame: the picture scaled until the photo fits inside it both ways.
    const double scale = std::max(width / box_width, height / box_height);
    double frame_width = std::ceil(box_width * scale);
    double frame_height = std::ceil(box_height * scale);

    // Past the device's limits, the frame and the photo shrink together.
    const double longest = std::max(frame_width, frame_height);
    // A limit of 0 is no limit.
    const double fit_side = limits.largest_side > 0 ? limits.largest_side / longest : 1.0;

    const double fit_pixels = limits.most_pixels > 0.0
                                  ? std::sqrt(limits.most_pixels / (frame_width * frame_height))
                                  : 1.0;
    const double fit = std::min({1.0, fit_side, fit_pixels});

    // Too large for this device: everything a share smaller, never past what it can draw.
    if (fit < 1.0) {
        frame_width = std::floor(frame_width * fit);
        frame_height = std::floor(frame_height * fit);
        width = std::min(std::floor(width * fit), frame_width);
        height = std::min(std::floor(height * fit), frame_height);
        out.limited = true;
    }

    out.width = whole(width);
    out.height = whole(height);
    out.frame_width = whole(frame_width);
    out.frame_height = whole(frame_height);

    return out;
}

std::array<float, 4> bars(int shape, float aspect) {
    const float want = shape_at(shape).aspect;

    // The picture's own shape: nothing cut.
    if (want <= 0.0f || aspect <= 0.0f) {
        return {};
    }

    // Narrower than the picture: bars at the sides; wider: at the top and the bottom.
    if (want < aspect) {
        const float side = (1.0f - want / aspect) * 0.5f;

        return {side, side, 0.0f, 0.0f};
    }

    const float edge = (1.0f - aspect / want) * 0.5f;

    return {0.0f, 0.0f, edge, edge};
}

std::string pixels_text(const Plan& plan) {
    return std::format("{}x{}", plan.width, plan.height);
}

}  // namespace openrac::frontend::photo_output
