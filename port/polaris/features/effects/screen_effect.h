// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A game's screen effects as native post passes (openrac_frame_screen_effect,
// docs/port/SCREEN_EFFECTS.md): the target as drawn so far copied, shrunk to a half, a quarter
// and an eighth, blurred there and put back over the target, with the game's tint, threshold and
// strength. Drawn by the 2D renderer where the recording puts the effect.
//
// What it holds on the GPU is made at the first effect and freed by release(), while the graphics
// device is open.

#pragma once

#include <array>
#include <cstddef>

#include "polaris/core/frame/frame_record.h"
#include "polaris/core/framebuffer.h"
#include "polaris/gpu/allocation_retry.h"
#include "polaris/gpu/program.h"
#include "polaris/gpu/texture.h"

namespace openrac::renderer {

struct RenderTarget;

// The screen effect passes and the copies they blur. Not copyable. Made, run and released on
// the thread that holds the graphics context.
class ScreenEffects {
public:
    ScreenEffects() = default;
    // Frees its GPU objects; the context must be current.
    ~ScreenEffects();
    ScreenEffects(const ScreenEffects&) = delete;
    ScreenEffects& operator=(const ScreenEffects&) = delete;

    // `effect` over `target` (its colour as drawn so far, read through `readable`, the
    // framebuffer it is resolved into when multisampled). Without memory for its copies the effect
    // is left out, and they are asked for again once AllocationRetry::kDelay has passed at `now`.
    void apply(
        const ScreenEffect& effect,
        const RenderTarget& target,
        unsigned readable,
        gpu::AllocationRetry::Clock::time_point now = gpu::AllocationRetry::Clock::now()
    );
    // Frees its GPU objects and clears its failure, so the next effect builds them again. The
    // context must be current.
    void release();

private:
    // One size of the copy: two framebuffers to blur from one into the other, and which holds it.
    struct Level {
        std::array<FrameBuffer, 2> buffers;  // The two halves of the ping-pong, the same size.
        std::size_t current = 0;             // Index of the last buffer written, always 0 or 1.

        // Returns the colour texture of the buffer last written.
        [[nodiscard]] unsigned texture() const { return buffers[current].colour_texture(); }

        // Returns the size's width in pixels.
        [[nodiscard]] int width() const { return buffers[0].width(); }

        // Returns the size's height in pixels.
        [[nodiscard]] int height() const { return buffers[0].height(); }
    };

    // Builds the program if needed; false, with the effects off, when it does not build.
    bool build();
    // Copies `target` from `readable` and sizes the three levels to it; false, with the reason in
    // `error`, when there is no memory for one of them.
    bool copy_target(const RenderTarget& target, unsigned readable, std::string& error);
    // Sizes the three levels to a `width` x `height` target; false, with the reason in `error`,
    // when a buffer cannot be made.
    bool size_levels(int width, int height, std::string& error);
    // Frees the frame's copy and the three levels, and keeps the program.
    void release_pictures();
    // Draws `effect`'s passes from the frame's copy and puts the result back in `target`.
    void draw_effect(const ScreenEffect& effect, const RenderTarget& target);
    // Draws `mode` from `source` (width x height) into `into`'s other buffer, which then holds it.
    void pass(int mode, unsigned source, int width, int height, Level& into);
    // Blurs `level` in place `times` times.
    void blur(Level& level, int times);
    // Draws `from`'s current picture into `into` with one bilinear read.
    void resample(const Level& from, Level& into);
    // The blurred half mixed over the part of the target behind the effect's depth, more with the
    // distance, as the game weighs it. Needs the target's own depth and its depth_lens.
    void mix_by_distance(const RenderTarget& target);
    // The copy put back over the target, from the frame's copy and the blurred half.
    void put_back(int mode, const RenderTarget& target);

    gpu::Program m_program;         // The one program of every pass (screen_effect.frag).
    gpu::Texture m_frame;           // The target as drawn so far, first row at the bottom.
    std::array<Level, 3> m_levels;  // A half, a quarter and an eighth of the target.
    // The effect being applied, kept for the passes it runs.
    ScreenEffect m_effect{};
    gpu::AllocationRetry m_retry;  // When the copies are asked for again after a refusal.
    // True once the shader failed; the effects stay off until release().
    bool m_failed = false;
};

}  // namespace openrac::renderer
