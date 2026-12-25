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

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace openrac::renderer::sharp_cells {

// An RGBA picture, 4 bytes a texel, top row first.
struct Picture {
    int width = 0, height = 0;         // Size in texels.
    std::vector<std::uint8_t> pixels;  // The texels.
};

// A rectangle of a picture, in its texels.
struct Area {
    int x = 0, y = 0, w = 0, h = 0;
};

// The side of the square a glyph is drawn from, in texels of its font.
inline constexpr int kGlyphSide = 16;

// A glyph drawn into a cell: what a texture pack may draw it from, and where it goes in the cell
// (cell texels, may be fractions). A glyph of the atlas has its square there; one of the game's
// font its place in the font's list (GlyphFont::glyphs), and no square. A glyph that `replaces` (a
// key's own picture) clears its place first when a pack's picture of it has any texel, so the
// pack's shape is the only one there.
struct Glyph {
    int ax = 0, ay = 0, aw = 0, ah = 0;            // Its square of the atlas; aw 0: none.
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;  // Its place in the cell, in cell texels.
    bool replaces = false;                         // A key's own picture, which clears its place.
    int font = -1;                                 // Its index in GlyphFont::glyphs, or -1.
    Area old{};                                    // Its square of the older atlas (OldAtlas).
    bool inked = false;  // What the cell's sharper picture draws on its blank one, no pack's.
};

// A cell of a texture: where it is (texels), its colours as the game's texels make them (RGB, w x h
// x 3 bytes, to know the texture by), its sharper picture (RGB, scale times as wide and tall), and
// the texels the game had there before it was painted (RGBA, w x h x 4; empty when not known), so a
// texture pack finds its picture of the game's own texture.
// A cell drawn from a glyph atlas (Page::atlas) also has its sharper picture without the glyphs
// (`blank`, the same size as `sharp`), its glyphs, first drawn first, and the colours they are
// drawn in. A texture pack's pictures of the atlas and of the game's font then draw them, so one
// picture of each gives every key its look.
struct Cell {
    int x = 0, y = 0, w = 0, h = 0;   // Its place in the texture, in texels.
    std::vector<std::uint8_t> rgb;    // Its colours as the game's texels make them.
    std::vector<std::uint8_t> sharp;  // Its sharper picture.
    std::vector<std::uint8_t> game;   // The game's texels before it was painted.
    std::vector<std::uint8_t> blank;  // Its sharper picture without the glyphs.
    std::vector<Glyph> glyphs;        // Its glyphs, first drawn first.
    std::array<std::uint8_t, 3> white{255, 255, 255};  // The glyphs' colour (RGB).
    std::array<std::uint8_t, 3> edge{128, 128, 128};   // The colour of their edge (RGB).
};

// A glyph of a game font that keys are drawn with: its cell in the font (texels), and how its
// square (kGlyphSide) shows the cell from its left edge: mirrored left to right, and moved down by
// `first` texels (and drawn again `second` down, when different).
struct FontGlyph {
    int fx = 0, fy = 0, fw = 0, fh = 0;  // Its cell in the font, in font texels.
    bool mirror = false;                 // The cell is shown mirrored left to right.
    int first = 0, second = 0;           // How far down each copy is moved, in font texels.
};

// The game font keys take glyphs from: the font as the game made it (RGBA, alpha 0x80 opaque), so a
// texture pack finds its picture of the font, and the glyphs.
struct GlyphFont {
    int width = 0, height = 0;       // Size in texels.
    std::vector<std::uint8_t> rgba;  // The font as the game made it.
    std::vector<FontGlyph> glyphs;   // The glyphs keys take from it.
};

// An older atlas a pack may still have a picture of: the hash its picture is named by, and its size
// in texels. Name 0: none.
struct OldAtlas {
    std::uint64_t name = 0;     // The hash in the picture's file name.
    int width = 0, height = 0;  // Its size, which Glyph::old counts in.
};

// A texture of `width` x `height` texels with sharper cells, and the atlas its cells' glyphs come
// from (none: no cell has glyphs). `shown` is the atlas as a dump shows it to pack makers, the
// same size, with this texture's own parts drawn in (none: the atlas itself); a pack still finds
// its picture by the atlas's name. `font`: the game font some of the glyphs come from.
struct Page {
    int width = 0, height = 0;              // The texture's size in texels.
    int scale = 1;                          // How many times larger the sharper pictures are.
    std::vector<Cell> cells;                // The cells.
    std::shared_ptr<const Picture> atlas;   // The glyph atlas, or null.
    std::shared_ptr<const Picture> shown;   // The atlas as a dump shows it, or null.
    std::shared_ptr<const GlyphFont> font;  // The game font of some glyphs, or null.
    OldAtlas old{};                         // The older atlas, for a pack without the atlas.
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
// wide and tall), and the rest of its Cell and Page.
struct Found {
    int x = 0, y = 0, w = 0, h = 0;                    // Its place in the texture, in texels.
    int scale = 1;                                     // The page's scale.
    std::vector<std::uint8_t> sharp;                   // Cell::sharp.
    std::vector<std::uint8_t> blank;                   // Cell::blank.
    std::vector<Glyph> glyphs;                         // Cell::glyphs.
    std::shared_ptr<const Picture> atlas;              // Page::atlas.
    std::shared_ptr<const Picture> shown;              // Page::shown.
    std::shared_ptr<const GlyphFont> font;             // Page::font.
    OldAtlas old{};                                    // Page::old.
    std::array<std::uint8_t, 3> white{255, 255, 255};  // Cell::white.
    std::array<std::uint8_t, 3> edge{128, 128, 128};   // Cell::edge.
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

// A texture pack's pictures the glyphs are drawn from, each of any size; null: the pack has none.
struct PackPictures {
    const Picture* atlas = nullptr;  // Its picture of the atlas (Found::atlas).
    const Picture* old = nullptr;    // Its picture of the older atlas, read when it has no `atlas`.
    const Picture* font = nullptr;   // Its picture of the game font (Found::font).
};

// The glyphs of `c` drawn over its blank picture `rgba` (width x height, `c.scale` texels a cell
// texel) with a pack's pictures (alpha 0x80 opaque, as the GS reads it). A glyph with a square of
// the atlas is drawn as the pack has it there. A glyph of the game's font is drawn from the pack's
// font: its colours next to the game's letters', and the grey edge after it. What the pack leaves
// out (a square fully clear or as it was dumped, no picture of the font) looks as it does without a
// pack: a key's own picture is then the game's key.
void draw_glyphs(
    const Found& c, const PackPictures& pack, int width, int height, std::uint8_t* rgba
);

}  // namespace openrac::renderer::sharp_cells
