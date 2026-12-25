// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The GPU state of one batched 2D draw, in native values (docs/port/FRAME_RECORDER.md, section 5):
// blend, alpha test, depth, texture combine, filter, wrap, write mask, scissor and targets. It holds
// no word of the game's and knows no graphics API: UiPainter makes it, DirectRenderer applies it.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "polaris/gpu/blend.h"

namespace openrac::renderer {

// What weighs a blend: the source's alpha, the destination's, or a constant.
enum class BlendWeight : std::uint8_t {
    SourceAlpha,
    DestinationAlpha,
    Constant
};

// The fixed set of blends the frame recorder's commands name (openrac/frame.h OPENRAC_BLEND_*).
enum class BlendMode : std::uint8_t {
    Opaque = 0,       // the source as it is
    Mix = 1,          // Cs w + Cd (1 - w): drawn over, by the source's alpha
    Add = 2,          // Cs w + Cd
    Subtract = 3,     // Cd - Cs w
    Multiply = 4,     // Cd (1 - w): the destination darkened by the source's alpha
    MixByTarget = 5,  // Cs w + Cd (1 - w), w the destination's alpha
};

// A blend as linear coefficients: colour = (source_k w + source_m) Cs + (dest_k w + dest_m) Cd,
// each k in {-1, 0, 1} and each m in {0, 1}, w the weight. `constant` is the weight when it is
// Constant: 1.0 full, up to about 2 (the games' constants reach 0xFF / 0x80). Colours are in the
// 2D path's units (0x80 = 1.0); alpha is written as the source's, never blended.
struct Blend {
    bool enabled = false;                           // False draws without blending.
    std::int8_t source_k = 1;                       // The source's weighted coefficient.
    std::uint8_t source_m = 0;                      // The source's fixed coefficient.
    std::int8_t dest_k = -1;                        // The destination's weighted coefficient.
    std::uint8_t dest_m = 1;                        // The destination's fixed coefficient.
    BlendWeight weight = BlendWeight::SourceAlpha;  // What w is.
    float constant = 0.0f;                          // The weight when it is Constant.

    // One of the named modes, weighed by the source's alpha.
    static Blend of(BlendMode mode) {
        Blend b;

        // Each mode changes only the coefficients that differ from the opaque default.
        switch (mode) {
            case BlendMode::Opaque:
                return b;
            case BlendMode::Mix:
                b.enabled = true;
                return b;
            case BlendMode::Add:
                b.enabled = true;
                b.dest_k = 0;
                return b;
            case BlendMode::Subtract:
                b.enabled = true;
                b.source_k = -1;
                b.dest_k = 0;
                return b;
            case BlendMode::Multiply:
                b.enabled = true;
                b.source_k = 0;
                return b;
            case BlendMode::MixByTarget:
                b.enabled = true;
                b.weight = BlendWeight::DestinationAlpha;
                return b;
        }

        return b;
    }

    bool operator==(const Blend&) const = default;
};

// A comparison, in the values the 2D shader reads (direct.frag alpha_test).
enum class Compare : std::uint8_t {
    Never = 0,
    Always = 1,
    Less = 2,
    LessEqual = 3,
    Equal = 4,
    GreaterEqual = 5,
    Greater = 6,
    NotEqual = 7,
};

// What a pixel that fails the alpha test still writes.
enum class FailWrites : std::uint8_t {
    Nothing = 0,
    Colour = 1,  // colour and alpha, no depth
    Depth = 2,   // depth only
    Rgb = 3,     // colour without alpha
};

// An alpha test: the compare against `reference`, and what a failing pixel still writes.
struct AlphaTest {
    Compare compare = Compare::Always;  // The compare; Always passes every pixel.
    std::uint8_t reference = 0;         // The value compared with, in colour units (0x80 = 1.0).
    FailWrites fail = FailWrites::Nothing;  // What a failing pixel still writes.

    bool operator==(const AlphaTest&) const = default;
};

// Against the reversed-depth buffer (bigger is nearer, cleared to 0).
enum class DepthCompare : std::uint8_t {
    Always,
    Never,
    GreaterEqual,
    Greater,
};

// A depth test against the reversed-depth buffer.
struct DepthTest {
    bool enabled = false;                         // False draws without testing depth.
    DepthCompare compare = DepthCompare::Always;  // The compare, used only when enabled.

    bool operator==(const DepthTest&) const = default;
};

// The largest depth of a `bits`-bit depth buffer (16, 24 or 32): the games' buffers' formats.
inline double depth_max(int bits) {
    return std::ldexp(1.0, bits) - 1.0;
}

// A depth `z` of a buffer whose largest value is `max` (bigger is nearer) where the 2D path draws
// it: the window's [0, 1] through a -1..1 clip range. Quads and depth rectangles both go through
// this one function, so the two compare equal at the same value. 0 is the far value a depth clear leaves.
inline float depth_clip(double z, double max) {
    const double depth = std::clamp(z / max, 0.0, 1.0);

    return static_cast<float>(depth * 2.0 - 1.0);
}

// How a texel and the vertex colour combine (the shader's tfx).
enum class TextureCombine : std::uint8_t {
    Modulate = 0,
    Decal = 1,
    Highlight = 2,
    Highlight2 = 3,
};

// A rectangle of the target's 2D pixels, both ends inclusive (the picture's 512 x 448, or an
// off-screen target's 512 square). A split-screen view's may lie past the picture's sides.
struct PixelRect {
    std::int32_t x0 = 0, x1 = 511, y0 = 0, y1 = 447;  // Left, right, top and bottom.

    bool operator==(const PixelRect&) const = default;
};

// Colour channels written (ColourWrites bits).
inline constexpr std::uint8_t kWriteRed = gpu::kRed, kWriteGreen = gpu::kGreen,
                              kWriteBlue = gpu::kBlue, kWriteAlpha = gpu::kAlpha,
                              kWriteColour = gpu::kAllChannels;

// The target namespace: off-screen panels by port id, from kRecordedTargets up (0 is the
// frame).
inline constexpr std::uint32_t kRecordedTargets = 0x10000;

}  // namespace openrac::renderer
