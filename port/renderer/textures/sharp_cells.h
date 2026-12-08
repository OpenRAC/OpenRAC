// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Sharper pictures of parts of the 2D layer's textures: a built-in that paints a texture of the
// game's (the key prompts, game/common/key_prompts.h), or a mod (openrac_api.sharp_cells), gives a
// picture of its cells several times as big, and the texture pool draws the texture from a picture
// that big, with those cells in it, so they stay sharp on a 4K screen. Only the picture on the GPU
// changes: the texture's texels, its hash, its distance field and the game's memory stay the
// game's.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace openrac::renderer::sharp_cells {

// An RGBA picture, 4 bytes a texel, top row first.
struct Picture {
    int width = 0, height = 0;         // Size in texels.
    std::vector<std::uint8_t> pixels;  // The texels.
};

// A part of a glyph atlas drawn into a cell: the part (atlas texels) and where it goes in the cell
// (cell texels, may be fractions). A part that `replaces` (a key's own picture) clears its place
// first when a pack's picture of it has any texel, so the pack's shape is the only one there.
struct Glyph {
    int ax = 0, ay = 0, aw = 0, ah = 0;            // The part of the atlas, in atlas texels.
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;  // Its place in the cell, in cell texels.
    bool replaces = false;                         // A key's own picture, which clears its place.
};

// A cell of a texture: where it is (texels), its colours as the game's texels make them (RGB, w x h
// x 3 bytes, to know the texture by), its sharper picture (RGB, scale times as wide and tall), and
// the texels the game had there before it was painted (RGBA, w x h x 4; empty when not known), so a
// texture pack finds its picture of the game's own texture.
// A cell drawn from a glyph atlas (Page::atlas) also has its sharper picture without the glyphs
// (`blank`, the same size as `sharp`) and its glyphs, first drawn first. A texture pack's picture
// of the atlas then draws them, so one picture gives every key its look.
struct Cell {
    int x = 0, y = 0, w = 0, h = 0;   // Its place in the texture, in texels.
    std::vector<std::uint8_t> rgb;    // Its colours as the game's texels make them.
    std::vector<std::uint8_t> sharp;  // Its sharper picture.
    std::vector<std::uint8_t> game;   // The game's texels before it was painted.
    std::vector<std::uint8_t> blank;  // Its sharper picture without the glyphs.
    std::vector<Glyph> glyphs;        // Its glyphs, first drawn first.
};

// A glyph of a game font that has a square of the glyph atlas: its cell in the font (texels), its
// square (atlas pixels, as Glyph's ax..ah), and how the square shows the cell: mirrored left to
// right, and moved down by `first` font texels (and drawn again `second` down, when different).
struct FontGlyph {
    int fx = 0, fy = 0, fw = 0, fh = 0;  // Its cell in the font, in font texels.
    int ax = 0, ay = 0, aw = 0, ah = 0;  // Its square in the atlas, in atlas pixels.
    bool mirror = false;                 // The cell is shown mirrored left to right.
    int first = 0, second = 0;           // How far down each copy is moved, in font texels.
};

// The game font a glyph atlas takes glyphs from: the font as the game made it (RGBA, alpha 0x80
// opaque), so a texture pack finds its picture of the font, and its glyphs' squares.
struct GlyphFont {
    int width = 0, height = 0;       // Size in texels.
    std::vector<std::uint8_t> rgba;  // The font as the game made it.
    std::vector<FontGlyph> glyphs;   // The glyphs that have squares in the atlas.
};

// A texture of `width` x `height` texels with sharper cells, and the atlas its cells' glyphs come
// from (none: no cell has glyphs). `shown` is the atlas as a dump shows it to pack makers, the
// same size, with this texture's own parts drawn in (none: the atlas itself); a pack still finds
// its picture by the atlas's name. `font`: the game font some of the atlas's glyphs come from.
struct Page {
    int width = 0, height = 0;              // The texture's size in texels.
    int scale = 1;                          // How many times larger the sharper pictures are.
    std::vector<Cell> cells;                // The cells.
    std::shared_ptr<const Picture> atlas;   // The glyph atlas, or null.
    std::shared_ptr<const Picture> shown;   // The atlas as a dump shows it, or null.
    std::shared_ptr<const GlyphFont> font;  // The game font of some glyphs, or null.
};

// Who gave pages: the built-ins (kBuiltIn, the key prompts) or a mod (its handle). Each owner's
// pages are its own: setting them leaves the others'.
using Owner = const void*;
// The owner of the built-ins' pages.
inline constexpr Owner kBuiltIn = nullptr;

// Replaces `owner`'s pages (none: it has none). Set them before the texels are changed, so the
// texture's first conversion finds them. Any thread.
void set(Owner owner, std::vector<Page> pages);

// Replaces the built-ins' pages: set(kBuiltIn, pages).
void set(std::vector<Page> pages);

// The texture `rgba` (width x height, as converted) drawn sharper: every texel scaled up smoothly,
// and the cells of every page that matches it put in (a page matches when each of its cells has
// its colours there). The first matching page sets the scale, and the others of that scale add
// their cells; the built-ins' pages come first, then the mods' in the order they first set pages,
// and an earlier page's cells are drawn over a later one's. False when no page matches. Any
// thread.
bool picture(int width, int height, const std::uint8_t* rgba, Picture& out);

// A painted cell found by unpainted(): where it is, its sharper picture (RGB, `scale` times as
// wide and tall), and its blank picture, glyphs, atlas and the atlas as dumped (Cell, Page).
struct Found {
    int x = 0, y = 0, w = 0, h = 0;         // Its place in the texture, in texels.
    int scale = 1;                          // The page's scale.
    std::vector<std::uint8_t> sharp;        // Cell::sharp.
    std::vector<std::uint8_t> blank;        // Cell::blank.
    std::vector<Glyph> glyphs;              // Cell::glyphs.
    std::shared_ptr<const Picture> atlas;   // Page::atlas.
    std::shared_ptr<const Picture> shown;   // Page::shown.
    std::shared_ptr<const GlyphFont> font;  // Page::font.
};

// The texture `rgba` (width x height) as the game made it: `game` gets its texels with the cells of
// every matching page put back to the game's own (Cell::game), and `cells` those cells. False when
// no page with the game's texels matches. Any thread.
bool unpainted(
    int width,
    int height,
    const std::uint8_t* rgba,
    std::vector<std::uint8_t>& game,
    std::vector<Found>& cells
);

// The glyphs of `c` drawn over its picture `rgba` (width x height, `c.scale` texels a cell texel)
// from `atlas`, a picture of c.atlas at any size (atlas_width x atlas_height): each part scaled
// smoothly and laid over what is under it (alpha 0x80 opaque, as the GS reads it).
void draw_glyphs(
    const Found& c,
    int atlas_width,
    int atlas_height,
    const std::uint8_t* atlas,
    int width,
    int height,
    std::uint8_t* rgba
);

// The glyph atlas the keys of `cells` are drawn from with a texture pack: the pack's picture of
// the atlas (`packed`, any size), and its picture of the game font (`font`, any size; Found::font).
// A square the pack left fully clear takes the font's glyph from the pack's font, else the dump's
// (Found::shown), so a pack only draws what it changes. A plate the pack left clear stays clear
// (the game's plate shows). False, and nothing made, when no cell has glyphs or the pack has
// neither picture.
bool packed_atlas(
    const std::vector<Found>& cells, const Picture* packed, const Picture* font, Picture& out
);

}  // namespace openrac::renderer::sharp_cells
