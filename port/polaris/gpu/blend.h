// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// How a draw's colour is mixed with what its target holds.

#pragma once

#include <cstdint>

namespace openrac::renderer::gpu {

// What a colour is multiplied by before the two are added.
enum class Factor : std::uint8_t {
    Zero,
    One,
    SourceColour,
    SourceAlpha,
    OneMinusSourceAlpha,
    TargetColour,
    TargetAlpha,
    OneMinusTargetAlpha,
    ConstantColour,
    ConstantAlpha,
    OneMinusConstantAlpha,
};

// How the two are put together.
enum class BlendOp : std::uint8_t {
    Add,
    TargetMinusSource,  // Held at 0, as no colour is below it.
    SourceMinusTarget,  // The same.
};

// The drawn colour times `source`, put together by `op` with the target's colour times `target`;
// the same for alpha.
struct Blend {
    Factor source = Factor::One;
    Factor target = Factor::Zero;
    Factor source_alpha = Factor::One;
    Factor target_alpha = Factor::Zero;
    BlendOp op = BlendOp::Add;

    // Returns whether any two draws mixed this way look alike.
    bool operator==(const Blend&) const = default;
};

// The drawn colour replaces the target's.
inline constexpr Blend kReplace{};

// The drawn colour over the target's by its alpha. The target's own alpha stays.
inline constexpr Blend kOver{
    .source = Factor::SourceAlpha,
    .target = Factor::OneMinusSourceAlpha,
    .source_alpha = Factor::Zero,
    .target_alpha = Factor::One,
};

// The channels a draw writes, one bit each.
inline constexpr std::uint8_t kRed = 1;
inline constexpr std::uint8_t kGreen = 2;
inline constexpr std::uint8_t kBlue = 4;
inline constexpr std::uint8_t kAlpha = 8;
inline constexpr std::uint8_t kAllChannels = kRed | kGreen | kBlue | kAlpha;

}  // namespace openrac::renderer::gpu
