// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Key prompts: while the player uses the keyboard and mouse, every button icon of the game (Cross,
// Circle, L1... and the two sticks) shows the player's keys instead ("SPACE", a mouse with its left
// button lit), and the game's come back when the gamepad is used again. Ratchet & Clank and Going
// Commando print a button as a 24 x 16 cell of row 96 of their three fonts: 256 x 128 texels of 8
// bits each, one palette of 256 colours for the three (32-bit, alpha 0x80 opaque, in the GS's CSM1
// order). The game sends the fonts to the GS from game memory each frame, so a cell changed there
// shows the next frame. Each key is drawn as the game draws its shoulder buttons: their own tab,
// with the letters taken out (a plane fitted to the four tabs' shading), and white letters with
// the game's grey edge, all in palette entries the tabs already use, so the palette is not
// changed. The game's cells are kept and put back. The fonts are only pictures: the game's logic
// never reads them.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "polaris/assets/textures/sharp_cells.h"

namespace openrac::key_prompts {

// The fonts' sizes: up to three fonts of 256 x 128 texels, a byte each, and one palette of 256
// colours of 4 bytes for the three (assumed).
inline constexpr int kFontsMax = 3;
inline constexpr std::uint32_t kFontWidth = 256;
inline constexpr std::uint32_t kFontBytes = 256u * 128u;
inline constexpr std::uint32_t kPaletteBytes = 1024;

// The cells, by their place along row 96: the eight buttons, then the left and right sticks.
enum Cell {
    kCross,
    kSquare,
    kTriangle,
    kCircle,
    L1,
    L2,
    R1,
    R2,
    kLeftStick,
    kRightStick,
    kCells
};

// What each cell shows: a key's name (openrac/keys.h: "KeyW", "MouseLeft"), drawn as its icon label
// (key_labels.h) or, for the mouse's buttons and wheel, a mouse; "Mouse" a mouse alone; any other
// text as it is (at most 5 letters, "WASD"); empty for the game's own icon.
using Labels = std::array<std::string, kCells>;

// How many times as big the glyph atlas is drawn (one atlas texel a glyph pixel).
inline constexpr int kGlyphAtlasScale = 4;

// The glyph atlas the keys' letters and mouse pictures come from, for a texture pack to replace as
// one picture: a square of 12 x 12 texels a glyph, white with the game's grey edge on clear (alpha
// 0x80 opaque, as the GS reads it). Rows
// A-M, N-Z, 0-9, signs, then the return, shift, backspace and space signs and the arrows (up,
// right, down, left), then the mouse (alone, left, right, middle and side button lit) and the
// wheel's ways; under them a tab key and a narrow key (24 x 16 each, clear: the game's key). All
// kGlyphAtlasScale times as big. The keys draw from a pack's picture of it (sharp_cells::Glyph);
// without one they look as the game's.
std::shared_ptr<const renderer::sharp_cells::Picture> glyph_atlas();

// A level's fonts in game memory.
struct Fonts {
    // Each font's texels in game memory, which the game owns; the first `count` are set.
    std::array<std::uint8_t*, kFontsMax> font{};

    // How many fonts are found, 2 or 3.
    int count = 0;

    // The fonts' shared palette in game memory, which the game owns.
    std::uint8_t* palette = nullptr;
};

// Where a game keeps its fonts: the effect bank's address (a word) and the effect texture table
// (16 bytes a texture: +8 the texels' offset, +0xA the palette's, in quadwords from the bank).
// Fonts 1 and 2 always, the third where it is loaded. False when they are not all in memory.
bool find_fonts(
    std::uint8_t* memory, std::uint32_t ram, std::uint32_t bank, std::uint32_t table, Fonts& out
);

// FNV-1a of the icons' row of cells of each font.
std::uint32_t hash(const Fonts& f);

// Paints `labels` as keys over the cells: false (nothing changed) when the fonts' shoulder tabs are
// not ones it can take the letters out of.
bool paint(const Fonts& f, const Labels& labels);

// Paints and puts back, tick by tick.
class Painter {
public:
    // Paints the cells or puts them back, once a tick.
    // `labels` while the keyboard and mouse are in use, all empty while the gamepad is; `f` the
    // fonts now. Paints when the fonts are new (a level loaded them, or another mod painted them)
    // or the labels changed; puts the game's cells back when the labels are all empty.
    void update(const Fonts& f, const Labels& labels);

    // Forgets what it painted (a level that is gone): nothing is put back.
    void forget() { m_painted = false; }

    // Returns whether the cells show keys now.
    [[nodiscard]] bool painted() const { return m_painted; }

private:
    // Puts the game's cells saved in `m_cells` back into `f`.
    void restore(const Fonts& f);

    // True while the cells show keys.
    bool m_painted = false;
    std::uint32_t m_hash = 0;  // the fonts' hash right after painting
    // The labels last painted.
    Labels m_labels{};

    // How many fonts were painted, and have their rows in `m_cells`.
    int m_count = 0;

    std::array<std::vector<std::uint8_t>, kFontsMax> m_cells;  // the game's icon rows
};

// ---- Fonts with a glyph table (Up Your Arsenal) ----
//
// Each font keeps its glyphs in a 4-bit image with 16-colour palettes, and a table says where each
// glyph is. A key goes over the game's own cell where that is a shoulder tab drawn in colours the
// keys share; else into clear space of the image, and the caller points the icon's glyph there.

// A rectangle of an image, in texels.
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

// An icon in another image of its font, one of 8 bits a texel: that image, the icon's cell in it and
// the 256-colour palette (RGBA, in CSM1 order) it is drawn with.
struct OtherCell {
    std::uint8_t* texels = nullptr;  // the image, in game memory; none: the icon is not in one
    int width = 0, height = 0;       // its size as the game draws it
    int rows = 0;                    // the rows its icons are in: no others are read or written
    Rect cell;
    const std::uint8_t* palette = nullptr;
};

// One font image of 4 bits a texel (the low half of a byte first), and what is in it.
struct SheetFont {
    std::uint8_t* texels = nullptr;             // the image, in game memory
    int width = 0, height = 0;                  // its size as the game draws it
    int rows = 0;                               // rows the game keeps for it (clear space in these)
    std::vector<const std::uint8_t*> palettes;  // every 16-colour palette (RGBA) it is drawn with
    std::vector<Rect> used;                     // every glyph's cell in it
    const std::uint8_t* key_palette = nullptr;  // the palette the keys are drawn with (L1's)
    Rect blank;                                 // the blank key's cell (a tab with no letters)
    Rect tab;                                   // the L1 tab's cell, with its letters
    std::array<Rect, kCells> own{};             // each icon's cell in this image; w 0: elsewhere
    std::array<const std::uint8_t*, kCells> own_palette{};  // and the palette it is drawn with
    std::array<int, kCells> width_of{};                     // each icon's width as drawn (16 or 32)
    std::array<OtherCell, kCells> other{};                  // each icon's cell in another image
};

// The game's letters keys are written in: an image of 4 bits a texel, the palette its letters are
// drawn with, and the cell of A-Z then 0-9 in it with how far down each is drawn.
struct SheetLetters {
    const std::uint8_t* texels = nullptr;
    int width = 0, height = 0;
    const std::uint8_t* palette = nullptr;
    std::array<Rect, 36> cells{};
    std::array<int, 36> down{};
};

// Where a key went: its cell, and whether it moved from the game's own (the caller points the
// icon's glyph there, drawn with SheetFont::key_palette). `other`: it is over the game's own cell in
// the font's other image (SheetFont::other).
struct Placed {
    Rect at;
    bool moved = false;
    bool other = false;
};

using Placement = std::array<Placed, kCells>;

// Paints `labels` as keys into each font (`letters`: the game's letters for them, none: the pixel
// letters) and gives the renderer the painted cells; `out` gets each font's placement. False, and
// nothing changed, when a font's keys cannot be made (no blank key, or an icon with neither clear
// space nor a cell of its own).
bool paint_sheets(
    const std::vector<SheetFont>& fonts,
    const SheetLetters* letters,
    const Labels& labels,
    std::vector<Placement>& out
);

// Takes the painted cells back from the renderer, once the caller has put the game's texels back.
void drop_pages();

}  // namespace openrac::key_prompts
