// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the 2D layer hands from the CPU to the GPU: UiPainter (ui_painter.h) makes the draws and
// their vertices, DirectRenderer (direct.h) draws them.

#pragma once

#include <array>
#include <cstdint>

#include "polaris/assets/textures/texture_pool.h"
#include "polaris/features/direct/draw_state.h"
#include "polaris/features/effects/screen_effect.h"

namespace openrac::renderer {

// The game's screen, in its own pixels: 512 x 448 for PAL Ratchet & Clank.
struct DirectConfig {
    int screen_width = 512;
    int screen_height = 448;
};

// One vertex as the GPU gets it (28 bytes).
struct DirectVertex {
    float x, y, z;         // normalised device coordinates; z from the game's depth
    float s, t, q;         // texture coordinates times q (divided per pixel)
    std::uint8_t rgba[4];  // the colour, 0x80 = 1.0
};

static_assert(sizeof(DirectVertex) == 28);

// The GPU state of a draw. Two draws in a row with equal states are merged.
struct DirectState {
    bool textured = false;                              // Samples a texture.
    TextureHandle texture = 0;                          // The pool's texture it samples.
    bool texture_full_alpha = false;                    // The texture's alpha runs to 0xFF.
    bool tcc = false;                                   // Alpha comes from the texture.
    TextureCombine combine = TextureCombine::Modulate;  // How texel and colour combine.
    bool linear_mag = false;                            // Magnifies linearly.
    bool linear_min = false;                            // Minifies linearly.
    bool clamp_s = false;                               // Clamps across, else repeats.
    bool clamp_t = false;                               // Clamps down, else repeats.
    Blend blend{};                                      // The blend.
    AlphaTest alpha_test{};                             // The alpha test.
    DepthTest depth{};                                  // The depth test.
    bool depth_write = true;                            // Writes depth.
    std::uint8_t colour_writes = kWriteColour;          // The kWrite* bits it writes.
    PixelRect scissor{};                                // The scissor, in the target's pixels.
    // Textured from the frame kept for the game's read-back (FrameSnapshot).
    bool snapshot = false;
    // The off-screen panel it is drawn into (FrameOp::TargetBegin), 0 for the frame.
    std::uint32_t target = 0;
    // The panel it samples, 0 for none.
    std::uint32_t source = 0;
    // A glyph of the 2D layer's text drawn natively: the texture is the font's distance field
    // (TexturePool::distance_field), its alpha the distance to the glyphs' edge.
    bool distance_field = false;
    // A picture the game's data gives, drawn larger than it is: cubic scaling instead of bilinear.
    bool sharp_scale = false;
    TextureHandle field = 0;  // its distance field, beside the texture itself
    // A font a texture pack replaced: 1 its drop shadow, 2 the text, 0 none of these. Drawn larger
    // than it is, its edge is made crisp from the sampled alpha: a big page's field would be 16
    // times its texels.
    int sharpen_alpha = 0;
    // The whole target's on a target wider than the picture, as a fade is (FrameOp::Wide).
    bool whole = false;
    // Cut at the picture's sides even with the HUD at the target's sides (FrameOp::PictureBand).
    bool picture = false;
    // Placed as the picture's (its shape, in the target's middle) but not cut at the picture's
    // sides on a wider target (FrameOp::Unclipped): what the television's edge cut off is drawn
    // there.
    bool unclipped = false;
    // Textured from the frame recorder's snapshot `id` (openrac_frame_snapshot), 0 for none.
    std::uint32_t snapshot_picture = 0;
    // Textured from a split-screen view's picture (FrameInput::view_pictures, a GPU texture), 0 for
    // none.
    unsigned view_picture = 0;

    bool operator==(const DirectState&) const = default;
};

// One draw: a state and the run of vertices drawn with it, or a vertexless step.
struct DirectDraw {
    DirectState state;        // its state
    std::uint32_t first = 0;  // first vertex
    std::uint32_t count = 0;  // vertices (three per triangle)
    // Not 0: no vertices, the mobys a FrameOp::Mobys names, drawn into state.target here
    // (FrameInput::target_mobys), about the target's centre, in its pixels.
    std::uint64_t mobys = 0;
    // The mobys' centre in the target's pixels.
    float centre_x = 0.0f, centre_y = 0.0f;
    // The first mobys since the target was last drawn into otherwise (a new panel): its depth is
    // cleared first. Mobys drawn one after another (Ratchet, then the Clank on his back) share it.
    bool clear_depth = false;
    // Not 0: no vertices, the target as drawn so far kept as the recorder's snapshot `snapshot`
    // (openrac_frame_snapshot).
    std::uint32_t snapshot = 0;
    // Not None: no vertices, a native post pass over the target as drawn so far
    // (openrac_frame_screen_effect, polaris/features/effects/screen_effect.h).
    ScreenEffect screen{};

    // Drawn with no vertices of its own: mobys, a snapshot or a screen effect.
    [[nodiscard]] bool vertexless() const {
        return mobys != 0 || snapshot != 0 || screen.kind != ScreenEffectKind::None;
    }

    // Has something to draw.
    [[nodiscard]] bool draws() const { return count != 0 || vertexless(); }
};

// Draw diagnostics belong to the graphics owner; render jobs capture the producer's setting.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a per-thread setting, set by its owner
inline thread_local bool g_dump_draws = false;

// An off-screen panel covers this many of the game's pixels across and down (the largest
// the games use), drawn at kOffscreenScale to kOffscreenMaxScale times that resolution: as many
// screen pixels as the frame gives one of the game's rows, so a vendor or pause panel is as sharp as the HUD beside it.
inline constexpr int kOffscreenPixels = 512;
inline constexpr int kOffscreenScale = 2;     // the least scale
inline constexpr int kOffscreenMaxScale = 4;  // the most scale

}  // namespace openrac::renderer
