// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The intro a play the launcher started opens with: OpenRAC's logo on black, faded in and out
// while the launcher hides behind the game's window (docs/port/LAUNCHER_SESSION.md). This file is
// the picture and the timing; frontend::play_intro shows it.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace openrac::intro {

// The picture's size: the 4:3 frame every still is shown in, so the logo keeps its shape.
inline constexpr int kWidth = 1600;
inline constexpr int kHeight = 1200;

// The logo's width in the picture, as a share of the picture's width.
inline constexpr float kLogoShare = 0.4f;

// The intro's times in seconds: fade in from black, hold, fade out to black.
inline constexpr double kFadeIn = 0.4;
inline constexpr double kHold = 0.6;
inline constexpr double kFadeOut = 0.5;

// The black held before the fade in on Windows' desktop OpenGL, in seconds. A few frames after a
// borderless window covering the screen starts showing, the GPU driver takes the screen over from
// the desktop, and the monitor can stay dark a second or more then. On an NVIDIA card with a
// 280 Hz monitor, none of the intro showed without this black, part of it after 1 second and all
// of it after 2.
inline constexpr double kOpenGlLead = 2.0;

// Returns how far to black the picture is `seconds` into the intro: 1 at the start, 0 in the
// hold, 1 again at the end and after. The fades ease in and out, so they start and end softly.
[[nodiscard]] float black_at(double seconds);

// Returns the time in the fade out, from its start, at which the picture is `black` to black: a
// press jumps there, so the fade out starts from the picture as it is now.
[[nodiscard]] double fade_out_time(float black);

// Returns the logo (`logo`, straight RGBA, `logo_width` x `logo_height`) drawn over black at the
// centre of a `width` x `height` picture, as straight RGBA with full alpha. A logo larger than the
// picture is cut at its edges.
[[nodiscard]] std::vector<std::uint8_t> on_black(
    std::span<const std::uint8_t> logo, int logo_width, int logo_height, int width, int height
);

// Returns the intro's picture, kWidth x kHeight: the logo `svg` (docs/assets/openrac-logo-dark.svg)
// kLogoShare of its width, over black. Empty, with the reason in `why`, when it cannot be drawn.
[[nodiscard]] std::vector<std::uint8_t> picture(std::string svg, std::string& why);

}  // namespace openrac::intro
