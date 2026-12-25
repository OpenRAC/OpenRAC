// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The intro's picture and timing (intro.h).

#include "intro.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

#include "polaris/assets/textures/pack_pictures.h"

namespace openrac::intro {
namespace {

// Bytes a pixel: red, green, blue, alpha.
constexpr std::size_t kChannels = 4;
// Full alpha, and the divisor of an 8-bit blend.
constexpr int kOpaque = 255;
// The logo's side lengths in its SVG's view box (docs/assets/openrac-logo-dark.svg).
constexpr int kLogoViewWidth = 1271;
constexpr int kLogoViewHeight = 354;

// A fade's share done at `t` (0 to 1) of its time: slow at both ends (smoothstep).
double ease(double t) {
    return t * t * (3.0 - 2.0 * t);
}

}  // namespace

float black_at(double seconds) {
    // Before the fade in ends: from black to the logo.
    if (seconds < kFadeIn) {
        return static_cast<float>(1.0 - ease(std::max(seconds, 0.0) / kFadeIn));
    }

    const double out_from = kFadeIn + kHold;

    // The hold shows the logo as it is.
    if (seconds < out_from) {
        return 0.0f;
    }

    return static_cast<float>(ease(std::min((seconds - out_from) / kFadeOut, 1.0)));
}

double fade_out_time(float black) {
    const double y = std::clamp(static_cast<double>(black), 0.0, 1.0);

    // The inverse of ease(): 3t^2 - 2t^3 = y.
    return (0.5 - std::sin(std::asin(1.0 - 2.0 * y) / 3.0)) * kFadeOut;
}

std::vector<std::uint8_t> on_black(
    std::span<const std::uint8_t> logo, int logo_width, int logo_height, int width, int height
) {
    std::vector<std::uint8_t> picture(
        static_cast<std::size_t>(std::max(width, 0)) * static_cast<std::size_t>(std::max(height, 0))
        * kChannels
    );

    // Black with full alpha everywhere first.
    for (std::size_t i = kChannels - 1; i < picture.size(); i += kChannels) {
        picture[i] = kOpaque;
    }

    // A logo whose bytes do not match its size is not drawn.
    if (logo_width <= 0 || logo_height <= 0
        || logo.size() < static_cast<std::size_t>(logo_width) * logo_height * kChannels) {
        return picture;
    }

    const int left = (width - logo_width) / 2;
    const int top = (height - logo_height) / 2;

    // Each logo row that falls inside the picture.
    for (int y = std::max(0, -top); y < logo_height && top + y < height; ++y) {
        // Each logo pixel of the row that falls inside the picture.
        for (int x = std::max(0, -left); x < logo_width && left + x < width; ++x) {
            const std::size_t from =
                (static_cast<std::size_t>(y) * logo_width + static_cast<std::size_t>(x))
                * kChannels;
            const std::size_t to =
                (static_cast<std::size_t>(top + y) * width + static_cast<std::size_t>(left + x))
                * kChannels;
            const int alpha = logo[from + 3];

            // Over black, a straight colour keeps its alpha's share: C * A.
            for (std::size_t c = 0; c < 3; ++c) {
                picture[to + c] = static_cast<std::uint8_t>((logo[from + c] * alpha) / kOpaque);
            }
        }
    }

    return picture;
}

std::vector<std::uint8_t> picture(std::string svg, std::string& why) {
    const int width = static_cast<int>(static_cast<float>(kWidth) * kLogoShare);
    const int height = width * kLogoViewHeight / kLogoViewWidth;
    const std::size_t tag = svg.find("<svg ");

    // The file is the repository's own; a missing tag means it was replaced by something else.
    if (tag == std::string::npos) {
        why = "the logo is not an SVG";
        return {};
    }

    // The SVG's full opacity is 255 here, not a game texture's 128 (pack_pictures.h).
    svg.insert(tag + 5, "data-max-alpha=\"255\" ");
    const auto logo = renderer::pack_pictures::rasterize_svg(std::move(svg), width, height, why);

    // A logo that cannot be drawn: `why` says why.
    if (!logo) {
        return {};
    }

    return on_black(logo->pixels, logo->width, logo->height, kWidth, kHeight);
}

}  // namespace openrac::intro
