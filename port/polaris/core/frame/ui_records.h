// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's records as the window draws them: UiQuad (the game's 12.4 coordinates, its texture
// named by its place in the game's texture memory, and the state it is drawn with) and UiItem
// (openrac/ui_item.h: screen pixels, an image named by the game's addresses), with the images they
// sample (UiImage). CPU only: the frame recorder (frame_record.h) and the renderer both use them.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "polaris/features/effects/effect_state.h"

namespace openrac::renderer {

struct Rgba8Image;

// A textured quad of the 2D layer the game drew through one of its 2D routines (rac1:
// DrawTexturedQuad, the HUD's sprite routines), drawn where its command comes: four corners in strip order (0-1-2, 1-2-3) in the chip's 12.4 screen
// coordinates as the game computed them, with their texel coordinates (12.4 both ways), the depth,
// the colour (RGBAQ's low word) and the texture (TEX0).
struct UiQuad {
    // Corners, in the chip's 12.4 screen coordinates.
    std::uint32_t x[4] = {}, y[4] = {};
    // Texel coordinates, 12.4.
    std::uint32_t u[4] = {}, v[4] = {};
    std::uint32_t z = 0xFFFFF0;  // The depth.
    std::uint32_t rgba = 0;      // RGBAQ's low word.
    std::uint64_t tex0 = 0;      // TEX0.
    std::uint32_t flags = 0;  // kUiGlyph: a glyph of text (drawn from a distance field); kUiSprite
    std::uint32_t corners[4] = {};  // with kUiCorners: each corner's colour, in place of rgba
    std::uint64_t wrap = 0;         // The texture's wrap, as the game's word (CLAMP_1).
    EffectState state{};            // How it is drawn; `tex0` says how texel and colour combine.
    std::int32_t origin[2] = {};    // The corners' coordinate of the target's top left, 12.4.
    PixelRect scissor{};            // What it is cut to, in the target's pixels.
    int depth_bits = 24;            // The size of `z`.
};

// UiQuad::flags: kUiSprite, an axis-aligned rectangle the game sends as a sprite (corners 0 and 3),
// whose texel mapping follows the sprite's rules (a panel drawn off-screen and sampled back).
inline constexpr std::uint32_t kUiSprite = 2;

// UiQuad::flags: kUiGlyph, a glyph of text, drawn from a distance field.
inline constexpr std::uint32_t kUiGlyph = 1;

// UiQuad::flags: kUiShadow, a glyph drawn as text's drop shadow: the game draws the text again in
// black at (+1, +1) before it. It keeps the font's own alpha, soft as the console sampled it,
// rather than the sharp distance field the text itself is drawn from: a shadow sharpened the same
// way put its hard edge against the text's antialiased edge, and the text let it show through as
// black strokes over the letters.
inline constexpr std::uint32_t kUiShadow = 64;

// UiQuad::flags: kUiCorners, a colour for each corner (`corners`), each triangle in its last
// corner's colour as the GS draws one unshaded, or shaded between them with kUiShaded (the GS's
// Gouraud); kUiFlat, no texture (flat colour).
inline constexpr std::uint32_t kUiCorners = 4;
inline constexpr std::uint32_t kUiFlat = 8;
inline constexpr std::uint32_t kUiShaded = 32;

// UiQuad::flags: kUiOpaque, not blended with what is under it.
inline constexpr std::uint32_t kUiOpaque = 128;

// An 8-bit image's indices and its 256 colours in index order, as the game keeps them: what a
// PCSX2-format texture pack names a texture by (polaris/assets/textures/pcsx2_pack.h).
struct UiIndexed {
    std::vector<std::uint8_t> indices;   // One index per pixel.
    std::vector<std::uint32_t> palette;  // The 256 colours, in index order.
};

// An image the 2D layer draws natively (UiItem, pictures), decoded from the game's memory once per
// content: its hash names it, and the texture pool keeps one texture for each.
struct UiImage {
    std::uint64_t hash = 0;                   // Names the content.
    std::shared_ptr<const Rgba8Image> image;  // alpha in the game's units (0x80 opaque)
    // Its indices and palette, kept only while a PCSX2-format pack is loaded; null otherwise.
    std::shared_ptr<const UiIndexed> indexed;
    // One of many that take turns, as a film's pictures do: its texture goes soon after its last
    // draw (TexturePool::set_passing), where the others are kept.
    bool passing = false;
};

// A quad of the 2D layer the game drew natively from its data (openrac_game_ui_item). Corners in strip order in the game's screen pixels (its 2D screen,
// screen_width x screen_height), texel coordinates in the image's pixels, a colour each corner
// (0x80 = 1.0).
struct UiItem {
    // Corners in the game's screen pixels.
    float x[4] = {}, y[4] = {};
    // Texel coordinates in the image's pixels.
    float u[4] = {}, v[4] = {};
    std::uint32_t rgba[4] = {};    // Each corner's colour, 0x80 = 1.0.
    float clip[4] = {};            // With kUiItemClip: the area drawn to.
    float screen_width = 512.0f;   // The game's 2D screen width.
    float screen_height = 448.0f;  // The game's 2D screen height.
    std::uint32_t flags = 0;       // kUiItem*
    std::uint32_t image = 0;       // index into the recording's images; unused when flat
    // The HUD's placement (openrac_game_ui_item::side, ::place): 0 none.
    float side = 0.0f;
    std::uint32_t place = 0;  // The HUD's place; 0 none.
    float view[4] = {};       // With kUiItemView: the split-screen view it belongs to.
    float down = 0.0f;        // With kUiItemView: how far its place goes up or down.
    std::uint32_t line = 0;   // The line of text it is part of, one element of a place; 0 none.
};

// UiItem::flags: a glyph (drawn from its distance field), flat (no image), shaded between the
// corners' colours, cut to `clip`, magnified with nearest filtering, repeated past the image's
// edges, and its alpha alone put into the target's.
inline constexpr std::uint32_t kUiItemGlyph = 1;
inline constexpr std::uint32_t kUiItemFlat = 2;
inline constexpr std::uint32_t kUiItemShaded = 4;
inline constexpr std::uint32_t kUiItemClip = 8;
inline constexpr std::uint32_t kUiItemNearest = 16;
inline constexpr std::uint32_t kUiItemRepeat = 32;
inline constexpr std::uint32_t kUiItemMask = 64;

// UiItem::flags: part of one view of a split screen (`view`), which may reach past the screen's
// sides: cut to the view and placed within it.
inline constexpr std::uint32_t kUiItemView = 128;
// The item's colour times its alpha is added to the target.
inline constexpr std::uint32_t kUiItemAdd = 256;

}  // namespace openrac::renderer
