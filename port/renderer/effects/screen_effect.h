// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A game's screen effects as native post passes (openrac_frame_screen_effect,
// docs/port/SCREEN_EFFECTS.md): the target as drawn so far copied, shrunk to a half, a quarter
// and an eighth, blurred there and put back over the target, with the game's tint, threshold and
// strength. Drawn by the 2D renderer where the recording puts the effect, with renderer/gl/gl.h's
// calls, so it runs on OpenGL and on the Vulkan renderer alike.
//
// Its GL objects are made at the first effect and freed by release(), while the context is
// current.

#pragma once

#include <array>
#include <cstddef>

#include "renderer/frame/frame_record.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"

namespace openrac::renderer {

struct RenderTarget;

// The screen effect passes and the copies they blur. Not copyable. Made, run and released on
// the thread that holds the graphics context.
class ScreenEffects {
public:
    ScreenEffects() = default;
    // Frees its GL objects; the context must be current.
    ~ScreenEffects();
    ScreenEffects(const ScreenEffects&) = delete;
    ScreenEffects& operator=(const ScreenEffects&) = delete;

    // `effect` over `target` (its colour as drawn so far, read through `readable`, the
    // framebuffer it is resolved into when multisampled). Leaves the framebuffer, program, vertex
    // array and textures changed: the caller sets its own again.
    // Resource creation and copies select unit zero; processing owns texture units zero and one.
    void apply(const ScreenEffect& effect, const RenderTarget& target, unsigned readable);
    // Frees its GL objects and clears its failure, so the next effect builds them again. The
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

    // Builds the program and vertex array if needed and sizes the frame's copy and the three
    // levels to a `width` x `height` target. False, with the effects off, when one fails.
    bool prepare(int width, int height);
    // Sizes the frame's copy to a `width` x `height` target.
    void size_frame(int width, int height);
    // Sizes the three levels to a `width` x `height` target; false, with the effects off and the
    // reason in `error`, when a buffer cannot be made.
    bool size_levels(int width, int height, std::string& error);
    // Sets the passes' GL state, program and `effect`'s tint and threshold.
    void bind_state(const ScreenEffect& effect);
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
    // Copies only `target`'s local extent from `readable`, through texture unit zero.
    void copy_frame(const RenderTarget& target, unsigned readable);

    Shader m_shader;       // The one program of every pass (screen_effect.frag).
    unsigned m_vao = 0;    // The empty vertex array the passes draw with.
    unsigned m_frame = 0;  // The target as drawn so far, first row at the bottom.
    // The size m_frame was allocated at, in pixels.
    int m_frame_width = 0, m_frame_height = 0;
    std::array<Level, 3> m_levels;  // A half, a quarter and an eighth of the target.
    // The effect being applied, kept for the passes it runs.
    ScreenEffect m_effect{};
    // True once a shader or buffer failed; the effects stay off until release().
    bool m_failed = false;
};

}  // namespace openrac::renderer
