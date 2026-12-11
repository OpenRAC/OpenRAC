// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Key prompts painted over the game's button icons (key_prompts.h).

#include "key_prompts.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>

#include "key_labels.h"
#include "renderer/textures/sharp_cells.h"

namespace openrac::key_prompts {
namespace {

// The icons' row in each font and a cell's size, in texels (assumed).
constexpr std::uint32_t kRow = 96;
constexpr int kCellW = 24, kCellH = 16;
// Where each cell starts along the row (the "oe" glyph sits between the buttons and the sticks).
constexpr std::array<std::uint32_t, kCells> kCellU = {0, 24, 48, 72, 96, 120, 144, 168, 208, 232};
// The shoulder tabs' face inside a cell: x 4..22, y 3..13 (the tab's border around it).
constexpr int kFaceX0 = 4, kFaceX1 = 23, kFaceY0 = 3, kFaceY1 = 14;
// A narrow key, where the game's icon is a round button or a stick: the tab with four columns of
// its middle taken out, so it ends (x 19) where the round icon does and the text after it keeps its
// gap.
constexpr int kNarrowCut = 10, kNarrowLess = 4, kNarrowX1 = kFaceX1 - kNarrowLess;

// clang-format off
// A glyph: its character and its rows' bits, the leftmost pixel the highest of the glyph's width.
struct Big {
    // The character it draws.
    char c;
    // Its 7 rows, top first.
    std::uint8_t rows[7];
};
// A small glyph: its character and its rows' bits, as in Big.
struct Small {
    // The character it draws.
    char c;
    // Its 5 rows, top first.
    std::uint8_t rows[5];
};

// 5 x 7, for up to three letters.
constexpr Big kBig[] = {
    // Signs for keys whose names do not fit a narrow key: return, shift, backspace and space.
    {'\x01', {0x01, 0x01, 0x09, 0x1F, 0x08, 0x00, 0x00}},
    {'\x02', {0x04, 0x0A, 0x11, 0x1B, 0x0A, 0x0A, 0x0E}},
    {'\x03', {0x00, 0x04, 0x08, 0x1F, 0x08, 0x04, 0x00}},
    {'\x04', {0x00, 0x00, 0x00, 0x00, 0x11, 0x11, 0x1F}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
    {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
    {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
    {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {'=', {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}},
    {'[', {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}},
    {']', {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}},
    {'\\', {0x10, 0x10, 0x08, 0x04, 0x02, 0x01, 0x01}},
    {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
    {'#', {0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A}},
    {';', {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x04, 0x08}},
    {'\'', {0x0C, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00}},
    {'`', {0x08, 0x04, 0x02, 0x00, 0x00, 0x00, 0x00}},
    {',', {0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
    {'*', {0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00}},
    {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}},
};
// 3 x 5, for four or five letters and two lines.
constexpr Small kSmall[] = {
    {'A', {0x02, 0x05, 0x07, 0x05, 0x05}},
    {'B', {0x06, 0x05, 0x06, 0x05, 0x06}},
    {'C', {0x03, 0x04, 0x04, 0x04, 0x03}},
    {'D', {0x06, 0x05, 0x05, 0x05, 0x06}},
    {'E', {0x07, 0x04, 0x06, 0x04, 0x07}},
    {'F', {0x07, 0x04, 0x06, 0x04, 0x04}},
    {'G', {0x03, 0x04, 0x05, 0x05, 0x03}},
    {'H', {0x05, 0x05, 0x07, 0x05, 0x05}},
    {'I', {0x07, 0x02, 0x02, 0x02, 0x07}},
    {'J', {0x01, 0x01, 0x01, 0x05, 0x02}},
    {'K', {0x05, 0x05, 0x06, 0x05, 0x05}},
    {'L', {0x04, 0x04, 0x04, 0x04, 0x07}},
    {'M', {0x05, 0x07, 0x07, 0x05, 0x05}},
    {'N', {0x06, 0x05, 0x05, 0x05, 0x05}},
    {'O', {0x02, 0x05, 0x05, 0x05, 0x02}},
    {'P', {0x06, 0x05, 0x06, 0x04, 0x04}},
    {'Q', {0x02, 0x05, 0x05, 0x06, 0x03}},
    {'R', {0x06, 0x05, 0x06, 0x05, 0x05}},
    {'S', {0x03, 0x04, 0x02, 0x01, 0x06}},
    {'T', {0x07, 0x02, 0x02, 0x02, 0x02}},
    {'U', {0x05, 0x05, 0x05, 0x05, 0x07}},
    {'V', {0x05, 0x05, 0x05, 0x05, 0x02}},
    {'W', {0x05, 0x05, 0x07, 0x07, 0x05}},
    {'X', {0x05, 0x05, 0x02, 0x05, 0x05}},
    {'Y', {0x05, 0x05, 0x02, 0x02, 0x02}},
    {'Z', {0x07, 0x01, 0x02, 0x04, 0x07}},
    {'0', {0x07, 0x05, 0x05, 0x05, 0x07}},
    {'1', {0x02, 0x06, 0x02, 0x02, 0x07}},
    {'2', {0x06, 0x01, 0x02, 0x04, 0x07}},
    {'3', {0x06, 0x01, 0x02, 0x01, 0x06}},
    {'4', {0x05, 0x05, 0x07, 0x01, 0x01}},
    {'5', {0x07, 0x04, 0x06, 0x01, 0x06}},
    {'6', {0x03, 0x04, 0x07, 0x05, 0x07}},
    {'7', {0x07, 0x01, 0x02, 0x02, 0x02}},
    {'8', {0x07, 0x05, 0x07, 0x05, 0x07}},
    {'9', {0x07, 0x05, 0x07, 0x01, 0x06}},
    {'-', {0x00, 0x00, 0x07, 0x00, 0x00}},
    {'=', {0x00, 0x07, 0x00, 0x07, 0x00}},
    {'[', {0x06, 0x04, 0x04, 0x04, 0x06}},
    {']', {0x03, 0x01, 0x01, 0x01, 0x03}},
    {'\\', {0x04, 0x04, 0x02, 0x01, 0x01}},
    {'/', {0x01, 0x01, 0x02, 0x04, 0x04}},
    {'#', {0x05, 0x07, 0x05, 0x07, 0x05}},
    {';', {0x00, 0x02, 0x00, 0x02, 0x04}},
    {'\'', {0x02, 0x02, 0x00, 0x00, 0x00}},
    {'`', {0x04, 0x02, 0x00, 0x00, 0x00}},
    {',', {0x00, 0x00, 0x00, 0x02, 0x04}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x02}},
    {'*', {0x00, 0x05, 0x02, 0x05, 0x00}},
    {'+', {0x00, 0x02, 0x07, 0x02, 0x00}},
};
// clang-format on

// A palette index's place in CSM1 order: within each 32 entries the middle two groups of 8 trade.
std::uint32_t csm1(std::uint32_t i) {
    return (i & ~0x18u) | ((i & 8u) << 1) | ((i & 0x10u) >> 1);
}

// Returns where palette entry `i` starts: an entry is 4 bytes, in CSM1 order.
std::size_t entry_offset(std::uint32_t i) {
    return static_cast<std::size_t>(csm1(i)) * 4u;
}

// Returns texel row `y` of the icons' cells in `font`.
std::uint8_t* row_of(std::uint8_t* font, std::uint32_t y) {
    return font + static_cast<std::size_t>(kRow + y) * kFontWidth;
}

// The game's fonts hold a glyph in each 16 x 16 cell: A-M on the top row, N-Z on the next, the
// small letters on the two after, then 0-9 (Ratchet & Clank and Going Commando).
constexpr int kGlyphCell = 16;
constexpr int kGlyphArea = kGlyphCell * kGlyphCell;

// Returns texel `x`, `y`'s place in a glyph's cell, row by row.
std::size_t glyph_texel(int x, int y) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(kGlyphCell)
           + static_cast<std::size_t>(x);
}

constexpr int kLetters = 26;
constexpr int kDigitsRow = 4;
// The glyphs taken from the game: A-Z, then 0-9.
constexpr int kGameGlyphs = kLetters + 10;
// The capitals' rows in a glyph's cell as the port's own glyphs (kOwnGlyphs) have them.
constexpr int kOwnCapTop = 3;

// The port's own glyphs in the game font's style, for the signs the font has not: strokes two
// texels wide, rows 2 to 13 of a 16 x 16 cell (capitals on 3 to 12), 12 columns from the left; a
// row's bit 11 is its leftmost texel. Signs "\x01".."\x04" are return, shift, backspace and
// space; "\x05".."\x08" the arrow keys (up, right, down, left); "\x10".."\x14" the mouse (alone,
// then its left, right, middle or side button lit); "\x18".."\x1B" the wheel's ways (up, right,
// down, left).
struct OwnGlyph {
    // The character it draws.
    char c;
    // Its 12 rows, top first.
    std::uint16_t rows[12];
};

// clang-format off
constexpr OwnGlyph kOwnGlyphs[] = {
    {'-', {0x000, 0x000, 0x000, 0x000, 0x000, 0x3FC, 0x3FC, 0x000, 0x000, 0x000, 0x000, 0x000}},
    {'=', {0x000, 0x000, 0x000, 0x3FC, 0x3FC, 0x000, 0x000, 0x3FC, 0x3FC, 0x000, 0x000, 0x000}},
    {'[', {0x3F0, 0x3F0, 0x300, 0x300, 0x300, 0x300, 0x300, 0x300, 0x300, 0x300, 0x3F0, 0x3F0}},
    {']', {0x3F0, 0x3F0, 0x030, 0x030, 0x030, 0x030, 0x030, 0x030, 0x030, 0x030, 0x3F0, 0x3F0}},
    {'\\', {0x000, 0x600, 0x600, 0x300, 0x300, 0x180, 0x180, 0x0C0, 0x0C0, 0x060, 0x060, 0x000}},
    {'/', {0x000, 0x060, 0x060, 0x0C0, 0x0C0, 0x180, 0x180, 0x300, 0x300, 0x600, 0x600, 0x000}},
    {'#', {0x000, 0x198, 0x198, 0x7FE, 0x7FE, 0x198, 0x198, 0x7FE, 0x7FE, 0x198, 0x198, 0x000}},
    {';', {0x000, 0x000, 0x000, 0x180, 0x180, 0x000, 0x000, 0x000, 0x180, 0x180, 0x180, 0x300}},
    {'\'', {0x000, 0x180, 0x180, 0x180, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000}},
    {'`', {0x000, 0x300, 0x180, 0x0C0, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000}},
    {',', {0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x180, 0x180, 0x180, 0x300}},
    {'.', {0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x180, 0x180, 0x000}},
    {'*', {0x000, 0x000, 0x060, 0x666, 0x3FC, 0x0F0, 0x3FC, 0x666, 0x060, 0x000, 0x000, 0x000}},
    {'+', {0x000, 0x000, 0x060, 0x060, 0x060, 0x7FE, 0x7FE, 0x060, 0x060, 0x060, 0x000, 0x000}},
    {'\x01', {0x000, 0x003, 0x083, 0x183, 0x383, 0x7FF, 0x7FF, 0x380, 0x180, 0x080, 0x000, 0x000}},
    {'\x02', {0x000, 0x060, 0x0F0, 0x198, 0x30C, 0x79E, 0x198, 0x198, 0x198, 0x1F8, 0x1F8, 0x000}},
    {'\x03', {0x000, 0x0FF, 0x1FF, 0x37B, 0x7B7, 0xFCF, 0xFCF, 0x7B7, 0x37B, 0x1FF, 0x0FF, 0x000}},
    {'\x04', {0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x000, 0x606, 0x606, 0x7FE, 0x7FE, 0x000}},
    {'\x05', {0x000, 0x060, 0x0F0, 0x1F8, 0x3FC, 0x060, 0x060, 0x060, 0x060, 0x060, 0x060, 0x000}},
    {'\x06', {0x000, 0x000, 0x010, 0x018, 0x01C, 0x7FE, 0x7FE, 0x01C, 0x018, 0x010, 0x000, 0x000}},
    {'\x07', {0x000, 0x060, 0x060, 0x060, 0x060, 0x060, 0x060, 0x3FC, 0x1F8, 0x0F0, 0x060, 0x000}},
    {'\x08', {0x000, 0x000, 0x080, 0x180, 0x380, 0x7FE, 0x7FE, 0x380, 0x180, 0x080, 0x000, 0x000}},
    {'\x10', {0x1F8, 0x36C, 0x666, 0x666, 0x7FE, 0x7FE, 0x606, 0x606, 0x606, 0x606, 0x30C, 0x1F8}},
    {'\x11', {0x1F8, 0x3EC, 0x7E6, 0x7E6, 0x7FE, 0x7FE, 0x606, 0x606, 0x606, 0x606, 0x30C, 0x1F8}},
    {'\x12', {0x1F8, 0x37C, 0x67E, 0x67E, 0x7FE, 0x7FE, 0x606, 0x606, 0x606, 0x606, 0x30C, 0x1F8}},
    {'\x13', {0x1F8, 0x3FC, 0x6F6, 0x6F6, 0x7FE, 0x7FE, 0x606, 0x606, 0x606, 0x606, 0x30C, 0x1F8}},
    {'\x14', {0x1F8, 0x36C, 0x666, 0x666, 0x7FE, 0x7FE, 0x606, 0x786, 0x786, 0x606, 0x30C, 0x1F8}},
    {'\x18', {0x000, 0x000, 0x000, 0x000, 0x060, 0x0F0, 0x1F8, 0x3FC, 0x000, 0x000, 0x000, 0x000}},
    {'\x19', {0x000, 0x000, 0x080, 0x0C0, 0x0E0, 0x0F0, 0x0F0, 0x0E0, 0x0C0, 0x080, 0x000, 0x000}},
    {'\x1a', {0x000, 0x000, 0x000, 0x000, 0x3FC, 0x1F8, 0x0F0, 0x060, 0x000, 0x000, 0x000, 0x000}},
    {'\x1b', {0x000, 0x000, 0x010, 0x030, 0x070, 0x0F0, 0x0F0, 0x070, 0x030, 0x010, 0x000, 0x000}},
};
// clang-format on
constexpr int kOwnCount = static_cast<int>(std::size(kOwnGlyphs));
// The own glyphs' width and rows, the cell row they start on, and the count of all glyphs.
constexpr int kOwnWidth = 12, kOwnRows = 12, kOwnTop = kOwnCapTop - 1;
constexpr int kGlyphs = kGameGlyphs + kOwnCount;

// How many times as big the sharp picture of a cell is: enough for a 4K screen (2160 lines over the
// game's 448).
constexpr int kSharp = 6;

// Sharp pixels a glyph texel may take, largest first: whole and half pixels only, so every
// stroke of a glyph is as wide as every other.
constexpr std::array<float, 6> kSteps = {4.0f, 3.5f, 3.0f, 2.5f, 2.0f, 1.5f};
// The capitals' middle row on a key, as the 5 x 7 letters had it (rows 5 to 11) and the game has
// its tab text.
constexpr float kMiddle = 8.5f;
// The capitals are at most as tall as the 5 x 7 letters (7 rows).
constexpr int kCapRows = 7;
// The step of every name of two glyphs or more, on one line or two, so that all names are one
// size; a single glyph, a function key (F1) or a picture is as large as fits.
constexpr float kNameStep = 2.0f;
// Glyph texels between two glyphs: as the game's own text has them, or one for a long name.
constexpr std::array<float, 2> kGlyphGaps = {2.0f, 1.0f};

// Where a sign taken from the game's font goes on a key: where the font has it, centred on the
// capitals' middle, or its top on theirs (the font keeps marks low or high for its text).
enum class Place : std::uint8_t {
    Keep,
    Middle,
    Top
};

// The signs the game's font has (cell column and row), in place of the port's own: a backslash is
// '/' mirrored and '=' two '-' one above the other.
struct FontSign {
    // The character it stands for.
    char c;
    // Its cell's column and row in the font.
    int col, row;
    // Where it goes on a key.
    Place place;
    // True to draw it mirrored across.
    bool mirror;
    // True to draw it twice, one above the other.
    bool twice;
};

// The font's signs and their cells (assumed).
constexpr std::array<FontSign, 10> kFontSigns = {{
    {'-', 5, 5, Place::Middle, false, false},
    {'=', 5, 5, Place::Middle, false, true},
    {'+', 10, 5, Place::Middle, false, false},
    {'/', 10, 4, Place::Keep, false, false},
    {'\\', 10, 4, Place::Keep, true, false},
    {';', 9, 5, Place::Keep, false, false},
    {',', 1, 5, Place::Keep, false, false},
    {'.', 0, 5, Place::Keep, false, false},
    {'\'', 4, 5, Place::Top, false, false},
    {'`', 1, 7, Place::Top, false, false},
}};
// Rows between the tops of the two '-' of '='.
constexpr int kTwiceApart = 4;

// A font sign as a key draws it: the rows its copies move down by (the second the same as the
// first when there is one), and whether it is mirrored; not `found` when its cell has no ink.
struct SignShift {
    bool found = false;
    bool mirror = false;
    int first = 0, second = 0;
};

// The glyphs keys are drawn from: the game's capitals and digits from one of its fonts, then the
// port's own (kOwnGlyphs), some of them then taken from the font (kFontSigns, `signs`). Each
// glyph's opacity (0 to 1) in its cell, where its ink starts and ends across (glyph texels,
// ink_edges), and the rows of the game's capitals' top and the one past their foot.
struct GlyphSet {
    std::array<std::array<float, kGlyphArea>, kGlyphs> alpha{};
    std::array<float, kGlyphs> left{}, right{};
    int cap_top = 0, cap_bottom = 0;
    std::array<SignShift, kFontSigns.size()> signs{};
};

// A glyph drawn in a cell: its opacity, and where its cell's top left goes (cell texels), at
// `scale` cell texels a glyph texel.
struct Letter {
    const std::array<float, kGlyphArea>* alpha = nullptr;
    float x = 0.0f, y = 0.0f, scale = 1.0f;
};

// A cell's picture: 0 the key's face, 1 white, 2 the letters' grey edge; the face's left and right
// end (x1 past it): a tab's, or a narrow key's; and the glyph atlas's parts drawn in it, in order.
// The glyphs drawn in it (GlyphSet), and the texels they made white.
struct Picture : std::array<std::array<std::uint8_t, kCellW>, kCellH> {
    int x0 = kFaceX0;
    int x1 = kFaceX1;
    std::vector<renderer::sharp_cells::Glyph> glyphs;
    std::vector<Letter> letters;
    std::array<std::array<bool, kCellW>, kCellH> lettered{};
};

// Which glyph of a GlyphSet a character is, or -1 for one it has not.
int glyph_index(char c) {
    // Key names are written in capitals.
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }

    // Digits follow the letters.
    if (c >= '0' && c <= '9') {
        return kLetters + (c - '0');
    }

    // The port's own glyphs follow the game's; the table is short, so a scan is enough.
    for (int i = 0; i < kOwnCount; ++i) {
        // One of the port's own signs.
        if (kOwnGlyphs[i].c == c) {
            return kGameGlyphs + i;
        }
    }

    return -1;
}

// The opacity of letter `l` at the point `px`, `py` (cell texels, a texel's centre at whole
// numbers), read linearly between its glyph's texels.
float letter_alpha(const Letter& l, float px, float py) {
    const float gx = (px + 0.5f - l.x) / l.scale - 0.5f;
    const float gy = (py + 0.5f - l.y) / l.scale - 0.5f;
    const int x0 = static_cast<int>(std::floor(gx));
    const int y0 = static_cast<int>(std::floor(gy));
    const float fx = gx - static_cast<float>(x0);
    const float fy = gy - static_cast<float>(y0);

    // Reads the glyph's opacity at its texel `x`, `y`; called below.
    const auto at = [&](int x, int y) {
        // Past the glyph's cell is clear.
        if (x < 0 || y < 0 || x >= kGlyphCell || y >= kGlyphCell) {
            return 0.0f;
        }

        return (*l.alpha)[glyph_texel(x, y)];
    };
    const float top = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * fx;
    const float bottom = at(x0, y0 + 1) + (at(x0 + 1, y0 + 1) - at(x0, y0 + 1)) * fx;

    return top + (bottom - top) * fy;
}

// A letter's opacity made sharp: its edge (opacity one half) as wide as one pixel of a picture
// `pixels` times as big as the cell.
float letter_cover(const Letter& l, float px, float py, int pixels) {
    const float sharpness = std::max(l.scale * static_cast<float>(pixels), 1.0f);

    return std::clamp((letter_alpha(l, px, py) - 0.5f) * sharpness + 0.5f, 0.0f, 1.0f);
}

// The mouse, 9 x 10: its outline, its two buttons and the wheel between them.
constexpr std::array<std::uint16_t, 10> kMouse =
    {0x0FE, 0x111, 0x111, 0x111, 0x1FF, 0x101, 0x101, 0x101, 0x101, 0x0FE};
// A wheel's way, 5 x 3, pointing up.
constexpr std::uint8_t kWheelArrow[3] = {0x04, 0x0E, 0x1F};
// An arrow key's arrow, 7 x 7, pointing up.
constexpr std::uint8_t kArrow[7] = {0x08, 0x1C, 0x2A, 0x49, 0x08, 0x08, 0x08};

// The mouse's part drawn lit.
enum class MouseLit {
    None,
    Left,
    Right,
    Middle,
    Side
};

// Which way a picture drawn pointing up is turned.
enum class Turn {
    Up,
    Right,
    Down,
    Left
};

// The glyph atlas (key_prompts.h glyph_atlas()): squares of kAtlasCell texels, one glyph each, in
// rows by kind, and under them the two keys' own pictures (a tab and a narrow key, 24 x 16 each).
constexpr int kAtlasCell = 12;
constexpr int kAtlasCols = 14;
// The glyphs take rows 0 to 5; the keys go under them.
constexpr int kAtlasKeysY = 6 * kAtlasCell;
constexpr int kAtlasWidth = kAtlasCols * kAtlasCell;
constexpr int kAtlasHeight = kAtlasKeysY + kCellH;
// The rows of characters; "\x01".."\x04" are the signs of return, shift, backspace and space.
constexpr std::array<std::string_view, 5> kAtlasText =
    {"ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "0123456789", "-=[]\\/#;'`,.*+", "\x01\x02\x03\x04"};
// Row 4 goes on with the arrow keys' arrows (up, right, down, left); row 5 holds the mouse (alone,
// then each button lit: left, right, middle, side) and the wheel's ways (up, right, down, left).
constexpr int kAtlasArrowCol = 4, kAtlasArrowRow = 4, kAtlasMouseRow = 5, kAtlasWheelCol = 5;

// Where a glyph's square is in the atlas (texels).
struct AtlasCell {
    int col = 0, row = 0;
};

// Returns where character `c` is in the atlas, or nothing for one it has not.
std::optional<AtlasCell> atlas_char(char c) {
    // Each row of characters is searched in turn.
    for (std::size_t row = 0; row < kAtlasText.size(); ++row) {
        // The first row with `c` gives its column.
        if (const std::size_t col = kAtlasText[row].find(c); col != std::string_view::npos) {
            return AtlasCell{static_cast<int>(col), static_cast<int>(row)};
        }
    }

    return std::nullopt;
}

// Where a glyph is drawn in a cell: its top left (cell texels), and `scale` times its atlas size.
struct Spot {
    float left = 0.0f;
    float top = 0.0f;
    float scale = 1.0f;
};

// A glyph of `w` x `h` bits drawn at `spot`: its atlas square, drawn so the glyph's box (with its
// grey edge) is where the cell's is.
void place(Picture& p, AtlasCell at, int w, int h, Spot spot) {
    const int ox = (kAtlasCell - (w + 1)) / 2;
    const int oy = (kAtlasCell - h) / 2;
    const int s = kGlyphAtlasScale;

    p.glyphs.push_back(
        {at.col * kAtlasCell * s,
         at.row * kAtlasCell * s,
         kAtlasCell * s,
         kAtlasCell * s,
         spot.left - static_cast<float>(ox) * spot.scale,
         spot.top - static_cast<float>(oy) * spot.scale,
         kAtlasCell * spot.scale,
         kAtlasCell * spot.scale}
    );
}

// Sets texel `x`, `y` of the picture to `v`.
void put(Picture& p, int x, int y, std::uint8_t v) {
    // Only the face is drawn on; the key's border keeps its picture.
    if (x >= p.x0 && x < p.x1 && y >= kFaceY0 && y < kFaceY1) {
        p[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = v;
    }
}

// A picture of `w` x `h` (rows of bits, the leftmost pixel the highest), turned, its top left at
// `left`, `top`.
template <class Plot>
void each_bit(const std::uint8_t* rows, int w, int h, Turn turn, Plot plot) {
    // Every set bit is plotted, row by row.
    for (int y = 0; y < h; ++y) {
        // The leftmost pixel is the row's highest bit.
        for (int x = 0; x < w; ++x) {
            // A clear bit draws nothing.
            if (((rows[y] >> (w - 1 - x)) & 1u) == 0) {
                continue;
            }

            int px = x;
            int py = y;

            // The bit's place turns with the picture.
            switch (turn) {
                // Pointing up is how the picture is stored.
                case Turn::Up:
                    break;
                // Down flips the rows.
                case Turn::Down:
                    py = h - 1 - y;
                    break;
                // Right is a quarter turn clockwise.
                case Turn::Right:
                    px = h - 1 - y;
                    py = x;
                    break;
                // Left is a quarter turn the other way.
                case Turn::Left:
                    px = y;
                    py = w - 1 - x;
                    break;
            }

            plot(px, py);
        }
    }
}

// The size of a picture of `w` x `h` bits once turned.
int turned_w(int w, int h, Turn turn) {
    return turn == Turn::Left || turn == Turn::Right ? h : w;
}

// A picture of `w` x `h` bits: rows of bits, the leftmost pixel the highest.
struct Bits {
    const std::uint8_t* rows = nullptr;
    int w = 0;
    int h = 0;
};

// Draws a picture of bits in white on the face at `left`, `top`, turned.
void draw_bits(Picture& p, int left, int top, Bits bits, Turn turn) {
    // The lambda is called by each_bit for each set bit, on this thread.
    each_bit(bits.rows, bits.w, bits.h, turn, [&](int x, int y) { put(p, left + x, top + y, 1); });
}

// The first column of the mouse's lit button: left at 1, middle at 3, right at 5.
int lit_column(MouseLit lit) {
    // The left button is the leftmost.
    if (lit == MouseLit::Left) {
        return 1;
    }

    // The right button is the rightmost.
    if (lit == MouseLit::Right) {
        return 5;
    }

    return 3;
}

// The mouse, 9 x 10, with a part lit.
template <class Plot>
void each_mouse_bit(MouseLit lit, Plot plot) {
    // The outline: 10 rows of 9 bits, bit 8 the leftmost.
    for (int y = 0; y < 10; ++y) {
        // Each of the 9 columns.
        for (int x = 0; x < 9; ++x) {
            // A set bit is part of the outline.
            if ((kMouse[static_cast<std::size_t>(y)] >> (8 - x)) & 1u) {
                plot(x, y);
            }
        }
    }

    // The side buttons sit under the thumb, low on the left.
    if (lit == MouseLit::Side) {
        // The side button: a 2 x 2 block, rows 5 to 6, columns 1 to 2.
        for (int y = 5; y <= 6; ++y) {
            // Its two columns.
            for (int x = 1; x <= 2; ++x) {
                plot(x, y);
            }
        }

        return;
    }

    // The lit button's first column.
    const int from = lit_column(lit);

    // An unlit mouse is the outline alone.
    if (lit != MouseLit::None) {
        // The lit button is 3 x 3 from row 1.
        for (int y = 1; y <= 3; ++y) {
            // Its three columns from `from`.
            for (int x = from; x < from + 3; ++x) {
                plot(x, y);
            }
        }
    }
}

// Draws the mouse, part `lit` lit, at `left`, `top`, and places its atlas square.
void draw_mouse(Picture& p, int left, int top, MouseLit lit) {
    // The lambda is called by each_mouse_bit for each set bit, on this thread.
    each_mouse_bit(lit, [&](int x, int y) { put(p, left + x, top + y, 1); });
    // The mouse's square is on the mouse row, by the part lit; the mouse is 9 x 10.
    place(
        p,
        {static_cast<int>(lit), kAtlasMouseRow},
        9,
        10,
        {static_cast<float>(left), static_cast<float>(top), 1.0f}
    );
}

// Returns the rows of `c` in the big or small letters, or nullptr for one they have not.
const std::uint8_t* glyph(char c, bool big) {
    // The big and small letters are two tables.
    if (big) {
        // The tables are short, so a scan is enough.
        for (const Big& g : kBig) {
            // Each character is in a table once.
            if (g.c == c) {
                return g.rows;
            }
        }
    } else {
        // The tables are short, so a scan is enough.
        for (const Small& g : kSmall) {
            // Each character is in a table once.
            if (g.c == c) {
                return g.rows;
            }
        }
    }

    return nullptr;
}

// One line of text, centred across the face, its top at `top`.
void draw_line(Picture& p, std::string_view text, bool big, int top) {
    // Big letters are 5 x 7, small 3 x 5, with one texel between letters.
    const int w = big ? 5 : 3;
    const int h = big ? 7 : 5;
    const int advance = w + 1;
    const int n = std::min(static_cast<int>(text.size()), (p.x1 - p.x0 + 1) / advance);
    const int left = (p.x0 + p.x1 - (n * advance - 1)) / 2;

    // Letters past those that fit are left out.
    for (int i = 0; i < n; ++i) {
        const char c = text[static_cast<std::size_t>(i)];

        // A character with no glyph leaves a gap.
        if (const std::uint8_t* rows = glyph(c, big)) {
            draw_bits(p, left + i * advance, top, {rows, w, h}, Turn::Up);
        }

        // The atlas has the large letters: a small one is drawn from it as tall as the small font.
        if (const auto at = atlas_char(c)) {
            const float scale = big ? 1.0f : 5.0f / 7.0f;
            // Centred on the small letter's box.
            const float shift = big ? 0.0f : (5.0f * scale - 3.0f) / 2.0f;

            // The atlas square of the big letter's 5 x 7 box.
            place(
                p,
                *at,
                5,
                7,
                {static_cast<float>(left + i * advance) - shift, static_cast<float>(top), scale}
            );
        }
    }
}

// The width of glyph `g`'s ink (glyph texels).
float ink_width(const GlyphSet& set, int g) {
    const auto i = static_cast<std::size_t>(g);

    return set.right[i] - set.left[i];
}

// Where glyph character `c` has its square in the glyph atlas.
AtlasCell atlas_square(char c) {
    const auto code = static_cast<unsigned char>(c);

    // The arrow keys' arrows, on row 4 after the signs.
    if (code >= 0x05 && code <= 0x08) {
        return {kAtlasArrowCol + (code - 0x05), kAtlasArrowRow};
    }

    // The mouse, alone or with a button lit, at the start of row 5.
    if (code >= 0x10 && code <= 0x14) {
        return {code - 0x10, kAtlasMouseRow};
    }

    // The wheel's ways, after the mice.
    if (code >= 0x18 && code <= 0x1B) {
        return {kAtlasWheelCol + (code - 0x18), kAtlasMouseRow};
    }

    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): every character a key or the atlas draws has a square
    return *atlas_char(c);
}

// Glyph `l` drawn in the key's texels: white where it covers half a texel, and its atlas square
// laid over it (the whole glyph cell: shown_atlas draws each glyph's cell in its square).
void put_glyph(Picture& p, char c, const Letter& l) {
    p.letters.push_back(l);

    // Every face texel is tested against the glyph.
    for (int ty = kFaceY0; ty < kFaceY1; ++ty) {
        // A narrow key's face ends sooner, so its own ends bound the columns.
        for (int tx = p.x0; tx < p.x1; ++tx) {
            // A texel mostly outside the glyph stays the face.
            if (letter_alpha(l, static_cast<float>(tx), static_cast<float>(ty)) < 0.5f) {
                continue;
            }

            put(p, tx, ty, 1);
            p.lettered[static_cast<std::size_t>(ty)][static_cast<std::size_t>(tx)] = true;
        }
    }

    const AtlasCell at = atlas_square(c);
    const int s = kGlyphAtlasScale;
    const float side = kGlyphCell * l.scale;

    p.glyphs.push_back(
        {at.col * kAtlasCell * s,
         at.row * kAtlasCell * s,
         kAtlasCell * s,
         kAtlasCell * s,
         l.x,
         l.y,
         side,
         side}
    );
}

// A line's size: sharp pixels a glyph texel, and glyph texels between two glyphs.
struct Fit {
    float step = 0.0f;
    float gap = 0.0f;
};

// The ink of `text` across, in glyph texels, with `gap` between its glyphs.
float line_width(const GlyphSet& set, std::string_view text, float gap) {
    float width = gap * static_cast<float>(text.size() - 1);

    // Each glyph's ink adds to the gaps between them.
    for (const char c : text) {
        width += ink_width(set, glyph_index(c));
    }

    return width;
}

// The largest step (kSteps), at most `most`, at which `text` fits `face` sharp pixels across, with
// one glyph texel spare each side for the grey edge, and its capitals at most kCapRows tall, with
// the game's gap or else a narrower one; step 0 when none fits.
Fit line_fit(const GlyphSet& set, std::string_view text, float face, float most) {
    const auto cap_rows = static_cast<float>(set.cap_bottom - set.cap_top);

    // The largest step is tried first, so the first fit is the largest.
    for (const float step : kSteps) {
        // At each step, the game's gap is tried before the narrower one.
        for (const float gap : kGlyphGaps) {
            // The first size small enough both ways.
            if (step <= most && (line_width(set, text, gap) + 2.0f) * step <= face
                && cap_rows * step <= static_cast<float>(kCapRows * kSharp)) {
                return {step, gap};
            }
        }
    }

    return {};
}

// One line of glyphs at `fit`, centred across the face, the capitals' middle on sharp row
// `middle`; every glyph starts on a whole sharp pixel.
void draw_glyph_line(
    Picture& p, const GlyphSet& set, std::string_view text, float middle, Fit fit
) {
    const auto face = static_cast<float>((p.x1 - p.x0) * kSharp);
    const auto cap_middle = static_cast<float>(set.cap_top + set.cap_bottom) / 2.0f;
    const float y = std::round(middle - cap_middle * fit.step);

    // The white centred on the face, as the game centres its own tab text.
    float x = static_cast<float>(p.x0 * kSharp)
              + std::round((face - line_width(set, text, fit.gap) * fit.step) / 2.0f);

    // Each glyph starts where the last one's ink and gap end.
    for (const char c : text) {
        const int g = glyph_index(c);
        const float left = std::round(x - set.left[static_cast<std::size_t>(g)] * fit.step);

        put_glyph(
            p,
            c,
            {&set.alpha[static_cast<std::size_t>(g)], left / kSharp, y / kSharp, fit.step / kSharp}
        );
        x += (ink_width(set, g) + fit.gap) * fit.step;
    }
}

// Whether every character of `text` has a glyph in a GlyphSet.
bool all_glyphs(std::string_view text) {
    return !text.empty()
           && std::all_of(text.begin(), text.end(), [](char c) { return glyph_index(c) >= 0; });
}

// A picture (picture_glyphs), a single glyph, a name ("SPACE") or a name on two lines ("NUM\n4"),
// centred on the face: false, and nothing drawn, when a character has no glyph or a line does not
// fit.
bool draw_glyph_text(Picture& p, const GlyphSet& set, std::string_view text, bool picture) {
    const auto face = static_cast<float>((p.x1 - p.x0) * kSharp);
    const float middle = kMiddle * kSharp;
    const std::size_t split = text.find('\n');

    // One line: a picture, a glyph or a name.
    if (split == std::string_view::npos) {
        // A function key: F and its number.
        const bool function_key = text.size() > 1 && text[0] == 'F'
                                  && std::all_of(text.begin() + 1, text.end(), [](char c) {
                                         return c >= '0' && c <= '9';
                                     });
        // A single glyph, a function key or a picture is as large as fits; names share one size.
        const float most = picture || function_key || text.size() == 1 ? kSteps[0] : kNameStep;
        // A character with no glyph makes the line not fit.
        const Fit fit = all_glyphs(text) ? line_fit(set, text, face, most) : Fit{};

        // A step of 0 means the text does not fit.
        if (fit.step <= 0.0f) {
            return false;
        }

        draw_glyph_line(p, set, text, middle, fit);
        return true;
    }

    const std::string_view first = text.substr(0, split);
    const std::string_view second = text.substr(split + 1);

    // A line with a character that has no glyph is not drawn.
    if (!all_glyphs(first) || !all_glyphs(second)) {
        return false;
    }

    // Both lines at the step the longer one fits, one face row apart.
    const float step = std::min(
        line_fit(set, first, face, kNameStep).step, line_fit(set, second, face, kNameStep).step
    );

    // A step of 0 means the longer line does not fit.
    if (step <= 0.0f) {
        return false;
    }

    const Fit top = line_fit(set, first, face, step);
    const Fit bottom = line_fit(set, second, face, step);
    // Each line's middle is half the capitals' height and half a face row from the key's middle.
    const float apart = (static_cast<float>(set.cap_bottom - set.cap_top) * step + kSharp) / 2.0f;

    draw_glyph_line(p, set, first, middle - apart, top);
    draw_glyph_line(p, set, second, middle + apart, bottom);

    return true;
}

// Few letters in the large font, more in the small one, two lines ("NUM\n4") in the small one
// one above the other; what does not fit is left out.
void draw_text(Picture& p, std::string_view text) {
    const std::size_t split = text.find('\n');

    // Two lines go in the small letters, 5 rows tall, at the face's top and foot.
    if (split != std::string_view::npos) {
        draw_line(p, text.substr(0, split), false, kFaceY0);
        draw_line(p, text.substr(split + 1), false, kFaceY1 - 5);
        return;
    }

    // The large letters when they fit the face (up to 3 on a tab, 2 on a narrow key).
    const bool big = static_cast<int>(text.size()) * 6 - 1 <= p.x1 - p.x0;

    // Centred down the face by the letters' height: 7 rows big, 5 small.
    draw_line(p, text, big, (kFaceY0 + kFaceY1 - (big ? 7 : 5)) / 2);
}

// The glyphs that draw a mouse or arrow key's `label` (kOwnGlyphs); empty for any other key.
std::string_view picture_glyphs(std::string_view label) {
    // The mouse's buttons and wheel, and the arrow keys, by their glyphs.
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 14> kPictures = {{
        {"Mouse", "\x10"},
        {"MouseLeft", "\x11"},
        {"MouseRight", "\x12"},
        {"MouseMiddle", "\x13"},
        {"WheelUp", "\x13\x18"},
        {"WheelRight", "\x13\x19"},
        {"WheelDown", "\x13\x1A"},
        {"WheelLeft", "\x13\x1B"},
        {"MouseBack", "\x14\x1B"},
        {"MouseForward", "\x14\x19"},
        {"ArrowUp", "\x05"},
        {"ArrowRight", "\x06"},
        {"ArrowDown", "\x07"},
        {"ArrowLeft", "\x08"},
    }};

    // The table is short, so a scan is enough.
    for (const auto& [name, glyphs] : kPictures) {
        // This key's picture.
        if (name == label) {
            return glyphs;
        }
    }

    return {};
}

// The game letters' grey edge, one texel to the right of the white.
void add_grey_edge(Picture& p) {
    // Every row of the face gets the edge.
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        // Each column but the face's first, which has nothing on its left.
        for (int x = p.x1 - 1; x > p.x0; --x) {
            auto& row = p[static_cast<std::size_t>(y)];

            // A face texel right of a white one turns grey.
            if (row[static_cast<std::size_t>(x)] == 0
                && row[static_cast<std::size_t>(x - 1)] == 1) {
                row[static_cast<std::size_t>(x)] = 2;
            }
        }
    }
}

// A key's name as its icon shows it: shorter on a narrow key.
std::string key_name(const std::string& label, bool narrow) {
    return narrow ? openrac::keys::narrow_icon_label(label) : openrac::keys::icon_label(label);
}

// The way the arrow of arrow key `label` ("ArrowUp") points.
Turn arrow_turn(const std::string& label) {
    // Up first.
    if (label == "ArrowUp") {
        return Turn::Up;
    }

    // Then down.
    if (label == "ArrowDown") {
        return Turn::Down;
    }

    // Then left; any other is right.
    if (label == "ArrowLeft") {
        return Turn::Left;
    }

    return Turn::Right;
}

// A cell's picture on a tab or a narrow key with nothing drawn yet: the key's own picture first, in
// place of the game's when a pack draws one.
Picture blank_picture(bool narrow) {
    Picture p{};

    // A narrow key's face ends sooner.
    p.x1 = narrow ? kNarrowX1 : kFaceX1;
    p.glyphs.push_back(
        {(narrow ? kCellW : 0) * kGlyphAtlasScale,
         kAtlasKeysY * kGlyphAtlasScale,
         kCellW * kGlyphAtlasScale,
         kCellH * kGlyphAtlasScale,
         0.0f,
         0.0f,
         static_cast<float>(kCellW),
         static_cast<float>(kCellH),
         true}
    );

    return p;
}

// The mouse on the left, its top at `top` and part `lit` lit, and the way `turn` it goes on the
// right.
void draw_mouse_way(Picture& p, bool narrow, int top, MouseLit lit, Turn turn) {
    // On a tab the mouse starts at column 6; on a narrow key at the face's left end.
    const int left = narrow ? p.x0 : 6;

    draw_mouse(p, left, top, lit);
    const bool across = turn == Turn::Left || turn == Turn::Right;
    // The 5 x 3 arrow goes right of the 9-wide mouse, nudged when turned across.
    const int ax = left + (across ? 11 : 10);
    const int ay = top + (across ? 2 : 3);

    draw_bits(p, ax, ay, {kWheelArrow, 5, 3}, turn);
    place(
        p,
        {kAtlasWheelCol + static_cast<int>(turn), kAtlasMouseRow},
        turned_w(5, 3, turn),
        turned_w(3, 5, turn),
        {static_cast<float>(ax), static_cast<float>(ay), 1.0f}
    );
}

// Draws the arrow of arrow key `label`, turned the way its key points.
void draw_arrow(Picture& p, const std::string& label) {
    // The arrow turns the way its key points.
    const Turn turn = arrow_turn(label);
    // The arrow is 7 x 7, centred on the face.
    const int ax = (p.x0 + p.x1 - 7) / 2;
    const int ay = (kFaceY0 + kFaceY1 - 7) / 2;

    draw_bits(p, ax, ay, {kArrow, 7, 7}, turn);
    place(
        p,
        {kAtlasArrowCol + static_cast<int>(turn), kAtlasArrowRow},
        7,
        7,
        {static_cast<float>(ax), static_cast<float>(ay), 1.0f}
    );
}

// Draws `label` without glyphs: a mouse or arrow key's picture, any other key's name in the pixel
// letters.
void draw_pixel_key(Picture& p, const std::string& label, bool narrow) {
    // The mouse is 10 rows tall, centred down the face.
    const int top = (kFaceY0 + kFaceY1 - 10) / 2;

    // The mouse alone, or a button of it lit.
    const auto mouse_only = [&](MouseLit lit) {
        draw_mouse(p, (p.x0 + p.x1 - 9) / 2, top, lit);
    };
    // The mouse on the left, the way it goes on the right.
    const auto mouse_way = [&](MouseLit lit, Turn turn) {
        draw_mouse_way(p, narrow, top, lit, turn);
    };

    // Each mouse or arrow key gets its picture; any other key its name in the pixel letters.
    if (label == "Mouse") {
        mouse_only(MouseLit::None);
    } else if (label == "MouseLeft") {
        mouse_only(MouseLit::Left);
    } else if (label == "MouseRight") {
        mouse_only(MouseLit::Right);
    } else if (label == "MouseMiddle") {
        mouse_only(MouseLit::Middle);
    } else if (label == "WheelUp") {
        mouse_way(MouseLit::Middle, Turn::Up);
    } else if (label == "WheelDown") {
        mouse_way(MouseLit::Middle, Turn::Down);
    } else if (label == "WheelLeft") {
        mouse_way(MouseLit::Middle, Turn::Left);
    } else if (label == "WheelRight") {
        mouse_way(MouseLit::Middle, Turn::Right);
    } else if (label == "MouseBack") {
        mouse_way(MouseLit::Side, Turn::Left);
    } else if (label == "MouseForward") {
        mouse_way(MouseLit::Side, Turn::Right);
    } else if (label.starts_with("Arrow")) {
        draw_arrow(p, label);
    } else {
        // Any other key: its name in the pixel letters.
        draw_text(p, key_name(label, narrow));
    }
}

// What a cell shows for `label` (Labels), on a tab or a narrow key: drawn from `set` (the game's
// letters and the port's own glyphs), or without one in the pixel letters.
Picture key_picture(const std::string& label, bool narrow, const GlyphSet* set) {
    Picture p = blank_picture(narrow);

    // Every key in the same glyphs, when there are glyphs for all of its label.
    if (set != nullptr) {
        const std::string_view glyphs = picture_glyphs(label);

        // A mouse or arrow draws its picture; any other key its name, shorter on a narrow key.
        const std::string text = !glyphs.empty() ? std::string(glyphs) : key_name(label, narrow);

        // Text the glyphs cannot draw falls back to the pixel letters below.
        if (draw_glyph_text(p, *set, text, !glyphs.empty())) {
            add_grey_edge(p);
            return p;
        }
    }

    draw_pixel_key(p, label, narrow);
    add_grey_edge(p);

    return p;
}

// The colour of a palette entry, and its sum of red, green and blue.
struct Rgb {
    double r = 0.0, g = 0.0, b = 0.0;
};

// Returns palette entry `i`'s colour; an entry is 4 bytes: red, green, blue, alpha (assumed).
Rgb rgb(const std::uint8_t* palette, std::uint8_t i) {
    const std::uint8_t* e = palette + entry_offset(i);

    return {static_cast<double>(e[0]), static_cast<double>(e[1]), static_cast<double>(e[2])};
}

// Alpha 0x80 is opaque, as the GS reads it.
constexpr std::uint8_t kOpaque = 0x80;

// Whether palette entry `i` is drawn opaque.
bool opaque(const std::uint8_t* palette, std::uint8_t i) {
    return palette[entry_offset(i) + 3u] >= kOpaque;
}

// A letter has at least this many half-opaque texels, and covers at most half its cell.
constexpr int kMinInk = 6;
// The capitals are at least this many glyph texels tall.
constexpr int kMinCap = 5;

// The game glyph `g`'s cell in a font (texels): A-M, N-Z on the top two rows, digits on row 4.
std::pair<int, int> glyph_cell(int g) {
    // A-M, then N-Z, then the digits.
    if (g < kLetters / 2) {
        return {g * kGlyphCell, 0};
    }

    // N-Z on the second row.
    if (g < kLetters) {
        return {(g - kLetters / 2) * kGlyphCell, kGlyphCell};
    }

    return {(g - kLetters) * kGlyphCell, kDigitsRow * kGlyphCell};
}

// Where a glyph's ink starts and ends across (glyph texels): where, on any row, its opacity read
// between texel centres (as the sharp picture reads it) crosses one half.
void ink_edges(const std::array<float, kGlyphArea>& alpha, float& left, float& right) {
    left = static_cast<float>(kGlyphCell);
    right = 0.0f;

    // Every row, and every boundary between two texels, the cell's edges included.
    for (int y = 0; y < kGlyphCell; ++y) {
        // `x` runs one past the last texel so a right edge at the cell's end is crossed too.
        for (int x = 0; x <= kGlyphCell; ++x) {
            // Reads the opacity at column `c` of row `y`, clear past the cell; called below.
            const auto at = [&](int c) {
                return c < 0 || c >= kGlyphCell ? 0.0f : alpha[glyph_texel(c, y)];
            };
            const float a = at(x - 1);
            const float b = at(x);

            // The half crossed between texel x-1's centre and texel x's.
            if ((a < 0.5f) != (b < 0.5f)) {
                const float edge = static_cast<float>(x) - 0.5f + (0.5f - a) / (b - a);

                // Clear to ink is a left edge, ink to clear a right one.
                left = a < 0.5f ? std::min(left, edge) : left;
                right = a < 0.5f ? right : std::max(right, edge);
            }
        }
    }
}

// Draws own glyph `own` into `alpha`, its first row at row `top`; rows past the cell are left out.
void draw_own_glyph(std::array<float, kGlyphArea>& alpha, const OwnGlyph& own, int top) {
    alpha.fill(0.0f);

    // Each of its rows, moved so its capitals sit on the game's.
    for (int r = 0; r < kOwnRows; ++r) {
        // Bit 11 is the leftmost column.
        for (int x = 0; x < kOwnWidth; ++x) {
            const int y = top + r;

            // Ink, inside the cell.
            if (((own.rows[r] >> (kOwnWidth - 1 - x)) & 1u) != 0 && y >= 0 && y < kGlyphCell) {
                alpha[glyph_texel(x, y)] = 1.0f;
            }
        }
    }
}

// The port's own glyphs (kOwnGlyphs) put in `set` after the game's, their capitals on the game's.
void add_own_glyphs(GlyphSet& set) {
    const int top = kOwnTop + set.cap_top - kOwnCapTop;

    // Each own glyph goes in its slot after the game's glyphs.
    for (int i = 0; i < kOwnCount; ++i) {
        const auto g = static_cast<std::size_t>(kGameGlyphs) + static_cast<std::size_t>(i);

        draw_own_glyph(set.alpha[g], kOwnGlyphs[i], top);
        ink_edges(set.alpha[g], set.left[g], set.right[g]);
    }
}

// A font sign's cell as read: each texel's opacity (mirrored when the sign is), and the rows of
// its body's top and foot (`bottom` -1: the cell has no ink).
struct SignCell {
    std::array<float, kGlyphArea> alpha{};
    int top = kGlyphCell;
    int bottom = -1;
};

// Reads `sign`'s cell from `font`.
SignCell read_sign(const FontSign& sign, const std::uint8_t* font, const std::uint8_t* palette) {
    SignCell out;

    // Every texel of the sign's cell.
    for (int y = 0; y < kGlyphCell; ++y) {
        // Read across, written mirrored when the sign is.
        for (int x = 0; x < kGlyphCell; ++x) {
            const std::size_t texel =
                static_cast<std::size_t>(sign.row * kGlyphCell + y) * kFontWidth
                + static_cast<std::size_t>(sign.col * kGlyphCell + x);
            // A palette entry is 4 bytes, alpha last; 0x80 and up is full opacity (assumed).
            const std::uint8_t a = palette[entry_offset(font[texel]) + 3u];
            const float alpha = static_cast<float>(std::min(a, kOpaque)) / kOpaque;
            const int to = sign.mirror ? kGlyphCell - 1 - x : x;

            out.alpha[glyph_texel(to, y)] = alpha;

            // The sign's body, not its soft rim.
            if (alpha >= 0.5f) {
                out.top = std::min(out.top, y);
                out.bottom = std::max(out.bottom, y);
            }
        }
    }

    return out;
}

// The rows the two copies of `sign` move down by (the same for a sign drawn once), for a body from
// row `top` to `bottom`, placed on the capitals of `set`.
std::pair<int, int> sign_rows(const FontSign& sign, const GlyphSet& set, int top, int bottom) {
    // Twice the rows from the sign's middle down to the capitals'.
    const int down = set.cap_top + set.cap_bottom - (top + bottom + 1);

    // '=' is two '-', kTwiceApart rows apart, about the capitals' middle.
    if (sign.twice) {
        const int first = (down - kTwiceApart) / 2;

        return {first, first + kTwiceApart};
    }

    int first = 0;

    // A middle sign moves half the way, a top sign to the capitals' top; the rest stay.
    switch (sign.place) {
        // Half the way to the capitals' middle.
        case Place::Middle:
            first = down / 2;
            break;
        // Its top on the capitals' top.
        case Place::Top:
            first = set.cap_top - top;
            break;
        // Where the font has it.
        case Place::Keep:
            break;
    }

    return {first, first};
}

// Raises texel `x`, `y` of `alpha` to `a`; a row past the cell is left out.
void raise_texel(std::array<float, kGlyphArea>& alpha, int x, int y, float a) {
    // Inside the cell.
    if (y >= 0 && y < kGlyphCell) {
        float& out = alpha[glyph_texel(x, y)];

        out = std::max(out, a);
    }
}

// Puts the sign read into `cell` in `alpha`, moved down by `first` and once more by `second`; rows
// moved past the cell are left out.
void copy_sign(
    std::array<float, kGlyphArea>& alpha,
    const std::array<float, kGlyphArea>& cell,
    int first,
    int second
) {
    alpha.fill(0.0f);

    // Each texel of the read cell is copied into the glyph, moved down.
    for (int y = 0; y < kGlyphCell; ++y) {
        // The move is down only, so columns stay.
        for (int x = 0; x < kGlyphCell; ++x) {
            const float a = cell[glyph_texel(x, y)];

            // Once at `first` and once at `second`; the two are the same for a sign drawn once.
            for (const int to : {y + first, y + second}) {
                raise_texel(alpha, x, to, a);
            }
        }
    }
}

// The signs the game's font has (kFontSigns) put in `set` in place of the port's own, placed on
// the capitals as a key needs them.
void add_font_signs(GlyphSet& set, const std::uint8_t* font, const std::uint8_t* palette) {
    // Each sign is read from its cell in the font, then placed.
    for (std::size_t i = 0; i < kFontSigns.size(); ++i) {
        const FontSign& sign = kFontSigns[i];
        const SignCell cell = read_sign(sign, font, palette);

        // A font without this sign keeps the port's.
        if (cell.bottom < 0) {
            continue;
        }

        const auto [first, second] = sign_rows(sign, set, cell.top, cell.bottom);

        set.signs[i] = {true, sign.mirror, first, second};
        const auto g = static_cast<std::size_t>(glyph_index(sign.c));

        copy_sign(set.alpha[g], cell.alpha, first, second);
        ink_edges(set.alpha[g], set.left[g], set.right[g]);
    }
}

// A font's texels counted for how flat its letters are: those with any ink, and those at full.
struct Ink {
    int any = 0;
    int full = 0;
};

// Reads game glyph `g` of `font` into `out` and counts its texels in `ink`. Returns how many of
// its texels are over half opaque.
int read_glyph(
    const std::uint8_t* font,
    const std::uint8_t* palette,
    int g,
    std::array<float, kGlyphArea>& out,
    Ink& ink
) {
    const auto [u, v] = glyph_cell(g);
    int count = 0;

    // Every texel of the glyph's cell.
    for (int y = 0; y < kGlyphCell; ++y) {
        // Across the row; the font is a byte a texel, rows kFontWidth apart.
        for (int x = 0; x < kGlyphCell; ++x) {
            const std::size_t texel =
                static_cast<std::size_t>(v + y) * kFontWidth + static_cast<std::size_t>(u + x);
            // A palette entry is 4 bytes, alpha last; 0x80 and up is full opacity (assumed).
            const std::uint8_t a = palette[entry_offset(font[texel]) + 3u];
            const float alpha = static_cast<float>(std::min(a, kOpaque)) / kOpaque;

            out[glyph_texel(x, y)] = alpha;
            // Texels with any ink, full ink and over half: for flatness and the letter test.
            ink.any += a > 0 ? 1 : 0;
            ink.full += a >= kOpaque ? 1 : 0;
            count += alpha >= 0.5f ? 1 : 0;
        }
    }

    return count;
}

// Sets the capitals' top and foot in `out`: E's, which has neither a rim above nor a tail below.
void cap_rows(GlyphSet& out) {
    const auto& e = out.alpha[static_cast<std::size_t>('E' - 'A')];

    out.cap_top = kGlyphCell;

    // E's rows give the capitals' height.
    for (int y = 0; y < kGlyphCell; ++y) {
        // Across the row.
        for (int x = 0; x < kGlyphCell; ++x) {
            // A row with E's body in it.
            if (e[glyph_texel(x, y)] >= 0.5f) {
                out.cap_top = std::min(out.cap_top, y);
                out.cap_bottom = std::max(out.cap_bottom, y + 1);
            }
        }
    }
}

// The capitals and digits of `font` with the port's own glyphs, and how flat its letters are
// (`flat`: the share of their texels at full opacity); none when a cell holds no letter (a font
// laid out otherwise).
std::unique_ptr<GlyphSet> read_font(
    const std::uint8_t* font, const std::uint8_t* palette, double& flat
) {
    auto set = std::make_unique<GlyphSet>();
    GlyphSet& out = *set;
    Ink ink;

    // Each game glyph, A-Z then 0-9, from its cell.
    for (int g = 0; g < kGameGlyphs; ++g) {
        const auto i = static_cast<std::size_t>(g);
        const int count = read_glyph(font, palette, g, out.alpha[i], ink);

        // An empty cell, or one mostly filled, is not a letter.
        if (count < kMinInk || count > kGlyphArea / 2) {
            return nullptr;
        }

        ink_edges(out.alpha[i], out.left[i], out.right[i]);
    }

    cap_rows(out);
    flat = static_cast<double>(ink.full) / static_cast<double>(std::max(ink.any, 1));

    // Capitals too short to be the game's.
    if (out.cap_bottom - out.cap_top < kMinCap) {
        return nullptr;
    }

    add_own_glyphs(out);
    add_font_signs(out, font, palette);

    return set;
}

// The glyphs from the game's flattest font: the one whose letters have one opacity, without a
// gradient (Ratchet & Clank's second font), and which font it is (`index`). None when no font has
// the game's layout.
std::unique_ptr<GlyphSet> game_font(const Fonts& f, int& index) {
    std::unique_ptr<GlyphSet> best;
    double best_flat = -1.0;

    index = -1;

    // Each font is read; the flattest with letters wins.
    for (int i = 0; i < f.count; ++i) {
        double flat = 0.0;
        auto font = read_font(f.font[static_cast<std::size_t>(i)], f.palette, flat);

        // A font with letters, flatter than the ones before.
        if (font && flat > best_flat) {
            best = std::move(font);
            best_flat = flat;
            index = i;
        }
    }

    return best;
}

// Puts `font` in `out` as the GS shows it: each texel becomes its palette entry's 4 bytes, red,
// green, blue, alpha.
void add_font_rgba(
    renderer::sharp_cells::GlyphFont& out, const std::uint8_t* font, const std::uint8_t* palette
) {
    out.rgba.reserve(static_cast<std::size_t>(kFontBytes) * 4u);

    // The font as the GS shows it, texel by texel.
    for (std::uint32_t i = 0; i < kFontBytes; ++i) {
        const std::uint8_t* e = palette + entry_offset(font[i]);

        out.rgba.insert(out.rgba.end(), e, e + 4);
    }
}

// Maps each game letter and digit's font cell in `out` to its atlas square.
void add_letter_glyphs(renderer::sharp_cells::GlyphFont& out) {
    const int s = kGlyphAtlasScale;

    // Each game letter and digit maps its font cell to its atlas square.
    for (int g = 0; g < kGameGlyphs; ++g) {
        const auto [u, v] = glyph_cell(g);
        // Glyphs 0 to 25 are A-Z, the rest 0-9.
        const char c =
            g < kLetters ? static_cast<char>('A' + g) : static_cast<char>('0' + g - kLetters);
        const AtlasCell at = atlas_square(c);

        out.glyphs.push_back(
            {u,
             v,
             kGlyphCell,
             kGlyphCell,
             at.col * kAtlasCell * s,
             at.row * kAtlasCell * s,
             kAtlasCell * s,
             kAtlasCell * s,
             false,
             0,
             0}
        );
    }
}

// Maps each sign of the font in `out` that `set` found to its atlas square, moved and mirrored as
// on the keys.
void add_sign_glyphs(renderer::sharp_cells::GlyphFont& out, const GlyphSet& set) {
    const int s = kGlyphAtlasScale;

    // The signs from the font, moved and mirrored as on the keys.
    for (std::size_t i = 0; i < kFontSigns.size(); ++i) {
        const SignShift& shift = set.signs[i];

        // A sign the font lacks keeps the port's glyph, which the atlas draws itself.
        if (!shift.found) {
            continue;
        }

        const AtlasCell at = atlas_square(kFontSigns[i].c);

        out.glyphs.push_back(
            {kFontSigns[i].col * kGlyphCell,
             kFontSigns[i].row * kGlyphCell,
             kGlyphCell,
             kGlyphCell,
             at.col * kAtlasCell * s,
             at.row * kAtlasCell * s,
             kAtlasCell * s,
             kAtlasCell * s,
             shift.mirror,
             shift.first,
             shift.second}
        );
    }
}

// The game font the glyph atlas's letters and digits come from, as the game made it, so a texture
// pack's picture of that font draws them too; none without one.
std::shared_ptr<const renderer::sharp_cells::GlyphFont> glyph_font(
    const Fonts& f, int index, const GlyphSet* set
) {
    // Without a font with letters there is nothing for a pack to draw from.
    if (index < 0 || set == nullptr) {
        return nullptr;
    }

    auto out = std::make_shared<renderer::sharp_cells::GlyphFont>();

    out->width = static_cast<int>(kFontWidth);
    out->height = static_cast<int>(kFontBytes / kFontWidth);
    add_font_rgba(*out, f.font[static_cast<std::size_t>(index)], f.palette);
    add_letter_glyphs(*out);
    add_sign_glyphs(*out, *set);

    return out;
}

// Returns how far apart two colours are: the sum of their channels' differences.
double distance(Rgb a, Rgb b) {
    return std::fabs(a.r - b.r) + std::fabs(a.g - b.g) + std::fabs(a.b - b.b);
}

// A font's blank key: its L1 tab with the letters taken out, and the entries its letters take.
struct Key {
    // The L1 tab's texels with the letters taken out.
    std::array<std::array<std::uint8_t, kCellW>, kCellH> cell{};
    // The palette entry of the letters' white.
    std::uint8_t white = 0;
    // The palette entry of the letters' grey edge.
    std::uint8_t edge = 0;
    double plane[3][3] = {};  // the face's shading: per channel, c0 + c1 x + c2 y
};

// Returns texel `x`, `y` of shoulder tab `t` (0 L1, 1 L2, 2 R1, 3 R2) of `font`.
std::uint8_t tab_texel(const std::uint8_t* font, int t, int x, int y) {
    return font
        [(kRow + static_cast<std::uint32_t>(y)) * kFontWidth + kCellU[L1 + t]
         + static_cast<std::uint32_t>(x)];
}

// The normal equations of a least-squares plane c0 + c1 x + c2 y, one per colour channel: the
// matrix `m` and each channel's right-hand side `v`; which of the palette's 256 entries the samples
// use, and how many samples there are.
struct PlaneSums {
    double m[3][3] = {};
    double v[3][3] = {};
    std::array<bool, 256> used{};
    int samples = 0;
};

// Whether the four shoulder tabs agree at face texel `x`, `y`: none has a letter there.
bool tabs_agree(const std::uint8_t* font, const std::uint8_t* palette, int x, int y) {
    // The darkest and brightest sum of the four tabs here, starting out of range.
    double lo = 1e9;
    double hi = -1e9;

    // The four shoulder tabs, L1 to R2.
    for (int t = 0; t < 4; ++t) {
        const Rgb c = rgb(palette, tab_texel(font, t, x, y));

        lo = std::min(lo, c.r + c.g + c.b);
        hi = std::max(hi, c.r + c.g + c.b);
    }

    // A sum is red + green + blue, at most 765; 15 apart or 330 bright marks a letter.
    // The letters are bright: a texel bright in all four is a stroke they share.
    return !(hi - lo >= 15.0 || hi >= 330.0);
}

// Adds the L1 tab's texel `x`, `y` to `sums` as one sample of the plane.
void add_sample(
    PlaneSums& sums, const std::uint8_t* font, const std::uint8_t* palette, int x, int y
) {
    const std::uint8_t i = tab_texel(font, 0, x, y);
    const Rgb c = rgb(palette, i);
    const double a[3] = {1.0, static_cast<double>(x), static_cast<double>(y)};
    const double ch[3] = {c.r, c.g, c.b};

    // Sum the normal equations: row `r` of the matrix and each channel's right-hand side.
    for (int r = 0; r < 3; ++r) {
        // Each column, and each channel.
        for (int k = 0; k < 3; ++k) {
            sums.m[r][k] += a[r] * a[k];
            sums.v[k][r] += a[r] * ch[k];
        }
    }

    sums.used[i] = true;
    ++sums.samples;
}

// The plane's normal equations summed over every face texel the four tabs agree on.
PlaneSums plane_sums(const std::uint8_t* font, const std::uint8_t* palette) {
    PlaneSums sums;

    // Every face texel the four tabs agree on is one sample of the plane.
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        // Across the face's row.
        for (int x = kFaceX0; x < kFaceX1; ++x) {
            // A texel with a letter on any tab is no sample.
            if (!tabs_agree(font, palette, x, y)) {
                continue;
            }

            add_sample(sums, font, palette, x, y);
        }
    }

    return sums;
}

// Returns the determinant of `a`.
double det3(const double (&a)[3][3]) {
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
           - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
           + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}

// Returns the determinant of `m` with column `col` swapped for the right-hand side `rhs`.
double swapped_det(const double (&m)[3][3], const double (&rhs)[3], int col) {
    double a[3][3];

    // The matrix with column `col` swapped for the right-hand side.
    for (int r = 0; r < 3; ++r) {
        // Across the row.
        for (int c = 0; c < 3; ++c) {
            a[r][c] = c == col ? rhs[r] : m[r][c];
        }
    }

    return det3(a);
}

// Solves `sums` into `coef`, each channel's plane, by Cramer's rule. False when there are fewer
// than 40 samples, or the matrix is singular: no plane to fit.
bool solve_plane(const PlaneSums& sums, double (&coef)[3][3]) {
    const double det = det3(sums.m);

    // Fewer than 40 samples, or a singular matrix, gives no plane to fit.
    if (sums.samples < 40 || std::fabs(det) < 1e-6) {
        return false;
    }

    // One plane per channel.
    for (int k = 0; k < 3; ++k) {
        // Each coefficient is one determinant over `det`.
        for (int col = 0; col < 3; ++col) {
            coef[k][col] = swapped_det(sums.m, sums.v[k], col) / det;
        }
    }

    return true;
}

// Copies the L1 tab's texels into `out.cell` and picks its letters' entries. The white: the tab's
// brightest entry; the edge: its entry nearest a middle grey. Both opaque: the clear texels around
// the tab are grey too, and would leave a hole in the key.
void read_tab(const std::uint8_t* font, const std::uint8_t* palette, Key& out) {
    double brightest = -1.0;
    double edge_off = 1e9;

    // Every texel of the L1 tab's cell: the key's texels, and its white and edge entries.
    for (int y = 0; y < kCellH; ++y) {
        // Across the row.
        for (int x = 0; x < kCellW; ++x) {
            const std::uint8_t i = tab_texel(font, 0, x, y);

            out.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = i;

            // A clear texel is no colour of the key's.
            if (!opaque(palette, i)) {
                continue;
            }

            const Rgb c = rgb(palette, i);

            // The brightest so far is the white.
            if (c.r + c.g + c.b > brightest) {
                brightest = c.r + c.g + c.b;
                out.white = i;
            }

            // The nearest so far to a middle grey (128 each) is the edge.
            if (distance(c, {128.0, 128.0, 128.0}) < edge_off) {
                edge_off = distance(c, {128.0, 128.0, 128.0});
                out.edge = i;
            }
        }
    }
}

// Returns the entry the face uses (`used`) nearest the colour `want`, or `texel` when none is.
std::uint8_t nearest_used(
    const std::uint8_t* palette,
    const Rgb& want,
    const std::array<bool, 256>& used,
    std::uint8_t texel
) {
    double best = 1e9;

    // Every one of the palette's 256 entries is looked at.
    for (int i = 0; i < 256; ++i) {
        const double d = distance(rgb(palette, static_cast<std::uint8_t>(i)), want);

        // Only entries the face uses, so the palette stays as it is.
        if (used[static_cast<std::size_t>(i)] && d < best) {
            best = d;
            texel = static_cast<std::uint8_t>(i);
        }
    }

    return texel;
}

// Gives every face texel of `out` far from the plane `coef`'s colour (a letter's) the nearest
// entry the face uses (`used`).
void take_letters_out(
    Key& out,
    const std::uint8_t* palette,
    const double (&coef)[3][3],
    const std::array<bool, 256>& used
) {
    // A face texel far from the plane's colour is a letter's; it takes the nearest face entry.
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        // Across the row.
        for (int x = kFaceX0; x < kFaceX1; ++x) {
            const Rgb want{
                coef[0][0] + coef[0][1] * x + coef[0][2] * y,
                coef[1][0] + coef[1][1] * x + coef[1][2] * y,
                coef[2][0] + coef[2][1] * x + coef[2][2] * y
            };
            auto& texel = out.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];

            // Within 24 of the plane (a sum of channel differences), the texel is face already.
            if (distance(rgb(palette, texel), want) <= 24.0) {
                continue;
            }

            texel = nearest_used(palette, want, used, texel);
        }
    }
}

// The shoulder tabs' shading is a plane in x and y: fitted to the texels the four tabs (L1, L2, R1,
// R2) agree on, then every face texel far from it takes the tabs' entry nearest the plane's colour.
bool blank_key(const std::uint8_t* font, const std::uint8_t* palette, Key& out) {
    const PlaneSums sums = plane_sums(font, palette);

    double coef[3][3] = {};

    // No plane fits the samples.
    if (!solve_plane(sums, coef)) {
        return false;
    }

    std::memcpy(out.plane, coef, sizeof coef);
    read_tab(font, palette, out);
    take_letters_out(out, palette, coef, sums.used);

    return true;
}

// A font's narrow key for the cell whose own texels are `own` (a row of the font at the cell's
// left): the tab without kNarrowLess columns of its middle, its shading squeezed to match, then the
// cell's own texels past it (where the game's round icon leaves them empty).
Key narrow_key(const Key& wide, const std::uint8_t* own) {
    Key k = wide;

    // Each row loses kNarrowLess columns from kNarrowCut on.
    for (int y = 0; y < kCellH; ++y) {
        auto& row = k.cell[static_cast<std::size_t>(y)];
        const auto& from = wide.cell[static_cast<std::size_t>(y)];

        // Columns past the cut move left; the last kNarrowLess come from the cell's own texels.
        for (int x = kNarrowCut; x < kCellW; ++x) {
            row[static_cast<std::size_t>(x)] =
                x + kNarrowLess < kCellW
                    ? from[static_cast<std::size_t>(x) + static_cast<std::size_t>(kNarrowLess)]
                    : own[static_cast<std::size_t>(y) * kFontWidth + static_cast<std::size_t>(x)];
        }
    }

    // The same shading from the face's left end to its right one, over the shorter face.
    const double squeeze = static_cast<double>(kFaceX1 - kFaceX0) / (kNarrowX1 - kFaceX0);

    // Each channel's plane is rescaled across, about the face's left end.
    for (auto& channel : k.plane) {
        channel[0] += channel[1] * kFaceX0 * (1.0 - squeeze);
        channel[1] *= squeeze;
    }

    return k;
}

// The texels of a cell that its white strokes go through.
using WhiteTexels = std::array<std::array<bool, kCellW>, kCellH>;

// A point in a cell (texels, a texel's centre at whole numbers).
struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

// Whether texel `x`, `y` of `white` is white; past the cell is not.
bool is_white(const WhiteTexels& white, int x, int y) {
    return x >= 0 && y >= 0 && x < kCellW && y < kCellH
           && white[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
}

// The distance from `p` to the segment from `a` to `b`.
float segment_distance(Point p, Point a, Point b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;

    const float t =
        std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);

    return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

// The distance from `p` to the strokes of white texel `x`, `y`: its dot, its strokes to the white
// texels right and below it (across a corner only where no side joins them), and the square of four
// white texels it is the top left of, filled.
float texel_distance(const WhiteTexels& white, int x, int y, Point p) {
    // Returns whether texel `x` + `dx`, `y` + `dy` is white; called below.
    const auto on = [&](int dx, int dy) {
        return is_white(white, x + dx, y + dy);
    };
    const Point t{static_cast<float>(x), static_cast<float>(y)};
    float d = std::hypot(p.x - t.x, p.y - t.y);

    // A stroke to the white texel on the right.
    if (on(1, 0)) {
        d = std::min(d, segment_distance(p, t, {t.x + 1.0f, t.y}));
    }

    // A stroke to the white texel below.
    if (on(0, 1)) {
        d = std::min(d, segment_distance(p, t, {t.x, t.y + 1.0f}));
    }

    // A diagonal stroke down right, only where no side joins the two.
    if (on(1, 1) && !on(1, 0) && !on(0, 1)) {
        d = std::min(d, segment_distance(p, t, {t.x + 1.0f, t.y + 1.0f}));
    }

    // A diagonal stroke down left, only where no side joins the two.
    if (on(-1, 1) && !on(-1, 0) && !on(0, 1)) {
        d = std::min(d, segment_distance(p, t, {t.x - 1.0f, t.y + 1.0f}));
    }

    // A square of four white texels is filled.
    if (on(1, 0) && on(0, 1) && on(1, 1) && p.x >= t.x && p.x <= t.x + 1.0f && p.y >= t.y
        && p.y <= t.y + 1.0f) {
        d = 0.0f;
    }

    return d;
}

// How much of a sharp pixel at `px`, `py` (in texels, a texel's centre at whole numbers) the white
// strokes of `white` cover: each white texel a dot one texel wide, joined to its white neighbours
// by strokes as wide (across a corner only where no side joins them), and a square of four white
// texels filled; smooth over one sharp pixel at the edge.
float stroke_cover(const WhiteTexels& white, float px, float py) {
    // Farther than any stroke that could cover the point.
    float d = 2.0f;
    const int cx = static_cast<int>(std::floor(px));
    const int cy = static_cast<int>(std::floor(py));

    // The white texels around the point, one each way.
    for (int y = cy - 1; y <= cy + 1; ++y) {
        // Each of the three columns.
        for (int x = cx - 1; x <= cx + 1; ++x) {
            // A texel that is not white has no stroke to measure.
            if (!is_white(white, x, y)) {
                continue;
            }

            d = std::min(d, texel_distance(white, x, y, {px, py}));
        }
    }

    return std::clamp((0.5f - d) * static_cast<float>(kSharp) + 0.5f, 0.0f, 1.0f);
}

// How much of the point `px`, `py` (cell texels) the glyphs of `p` cover, in a picture kSharp
// times as big; with `edge`, their grey edge: each glyph one of its own texels to the right, so the
// edge keeps to the glyph's size.
float letters_cover(const Picture& p, float px, float py, bool edge = false) {
    float cover = 0.0f;

    // The glyph that covers the point most gives its cover.
    for (const Letter& l : p.letters) {
        cover = std::max(cover, letter_cover(l, edge ? px - l.scale : px, py, kSharp));
    }

    return cover;
}

// A key's picture as the sharp picture reads it, texel by texel: the white strokes, and the colour
// under them.
struct Under {
    std::array<std::array<bool, kCellW>, kCellH> white{};
    std::array<std::array<Rgb, kCellW>, kCellH> colour{};
};

// The white strokes of `p` on `key` and the colour under them: on the face the smooth plane, on the
// tab around it the tab's texels.
Under texels_under(const Picture& p, const Key& key, const std::uint8_t* palette) {
    Under under;

    // The colour under the strokes, texel by texel.
    for (int y = 0; y < kCellH; ++y) {
        // Across the row.
        for (int x = 0; x < kCellW; ++x) {
            const auto sy = static_cast<std::size_t>(y);
            const auto sx = static_cast<std::size_t>(x);

            under.white[sy][sx] = p[sy][sx] == 1 && !p.lettered[sy][sx];
            const bool face = x >= p.x0 && x < p.x1 && y >= kFaceY0 && y < kFaceY1;

            // Reads channel `k` of the face's plane at this texel, clamped to a byte; called below.
            const auto plane = [&](int k) {
                return std::clamp(
                    key.plane[k][0] + key.plane[k][1] * x + key.plane[k][2] * y, 0.0, 255.0
                );
            };
            // The face takes the smooth plane; the tab around it keeps its texels.
            under.colour[sy][sx] =
                face ? Rgb{plane(0), plane(1), plane(2)} : rgb(palette, key.cell[sy][sx]);
        }
    }

    return under;
}

// Returns `u` blended to `v` by `t`.
double mix(double u, double v, double t) {
    return u + (v - u) * t;
}

// Returns `from` blended to `to` by `t`, channel by channel.
Rgb mix(const Rgb& from, const Rgb& to, double t) {
    return {mix(from.r, to.r, t), mix(from.g, to.g, t), mix(from.b, to.b, t)};
}

// The colour under the strokes at the point `px`, `py` (texels, a texel's centre at whole
// numbers), as the linear filter reads it.
Rgb under_at(const Under& under, float px, float py) {
    // The texels under the strokes, as the linear filter reads them.
    const int x0 = static_cast<int>(std::floor(px));
    const int y0 = static_cast<int>(std::floor(py));
    const double fx = px - static_cast<float>(x0);
    const double fy = py - static_cast<float>(y0);

    // Reads the texel at `tx`, `ty`, clamped to the cell; called below.
    const auto at = [&](int tx, int ty) {
        return under.colour[static_cast<std::size_t>(std::clamp(ty, 0, kCellH - 1))]
                           [static_cast<std::size_t>(std::clamp(tx, 0, kCellW - 1))];
    };
    const Rgb a = at(x0, y0);
    const Rgb b = at(x0 + 1, y0);
    const Rgb c = at(x0, y0 + 1);
    const Rgb d = at(x0 + 1, y0 + 1);

    return {
        mix(mix(a.r, b.r, fx), mix(c.r, d.r, fx), fy),
        mix(mix(a.g, b.g, fx), mix(c.g, d.g, fx), fy),
        mix(mix(a.b, b.b, fx), mix(c.b, d.b, fx), fy)
    };
}

// The colours a key's strokes are drawn in: their white, and their grey edge.
struct Inks {
    Rgb light;
    Rgb edge;
};

// The colour of the sharp pixel of `p` whose centre is at `px`, `py` (texels): the colour under
// the strokes, then their grey edge, then the strokes.
Rgb sharp_colour(const Under& under, const Picture& p, const Inks& inks, float px, float py) {
    // The grey edge: the strokes one texel to the right (glyphs one glyph texel), under them.
    const double strokes = std::max(stroke_cover(under.white, px, py), letters_cover(p, px, py));

    // The grey edge stops at the face's right end.
    const double shade = std::min<double>(
        std::max(stroke_cover(under.white, px - 1.0f, py), letters_cover(p, px, py, true)),
        px <= static_cast<float>(p.x1) - 0.5f ? 1.0 : 0.0
    );

    return mix(mix(under_at(under, px, py), inks.edge, shade), inks.light, strokes);
}

// A cell's picture kSharp times as big (RGB): the key's face shaded smoothly, the tab around it
// scaled up from its texels, and the strokes and their grey edge drawn sharp.
std::vector<std::uint8_t> sharp_picture(
    const Picture& p, const Key& key, const std::uint8_t* palette
) {
    const Under under = texels_under(p, key, palette);
    const Inks inks{rgb(palette, key.white), rgb(palette, key.edge)};
    const int w = kCellW * kSharp;
    const int h = kCellH * kSharp;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(w * h * 3));

    // Each sharp pixel, row by row, from its centre in texels.
    for (int y = 0; y < h; ++y) {
        const float py = (static_cast<float>(y) + 0.5f) / kSharp - 0.5f;

        // Across the row.
        for (int x = 0; x < w; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / kSharp - 0.5f;
            const Rgb colour = sharp_colour(under, p, inks, px, py);
            std::uint8_t* o = out.data() + static_cast<std::size_t>((y * w + x) * 3);

            o[0] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.r, 0.0, 255.0)));
            o[1] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.g, 0.0, 255.0)));
            o[2] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.b, 0.0, 255.0)));
        }
    }

    return out;
}

// The character glyph `g` of a GlyphSet draws: letters, then digits, then the port's own glyphs.
char glyph_char(int g) {
    // A letter.
    if (g < kLetters) {
        return static_cast<char>('A' + g);
    }

    // A digit.
    if (g < kGameGlyphs) {
        return static_cast<char>('0' + g - kLetters);
    }

    return kOwnGlyphs[g - kGameGlyphs].c;
}

// Every glyph of `set` drawn in its atlas square over the pixel art, white with a grey edge on
// clear: its whole cell, as put_glyph() lays the square over a key.
void draw_atlas_glyphs(renderer::sharp_cells::Picture& out, const GlyphSet& set) {
    const int s = kGlyphAtlasScale;
    // A glyph texel in square texels; the grey edge is one glyph texel to the right, as on a key.
    constexpr float kScale = static_cast<float>(kAtlasCell) / kGlyphCell;
    constexpr float kEdge = kScale;

    // Every glyph, each in its own square.
    for (int g = 0; g < kGlyphs; ++g) {
        const AtlasCell at = atlas_square(glyph_char(g));
        const Letter l{&set.alpha[static_cast<std::size_t>(g)], 0.0f, 0.0f, kScale};

        // Every texel of the glyph's atlas square.
        for (int y = 0; y < kAtlasCell * s; ++y) {
            // Across the row.
            for (int x = 0; x < kAtlasCell * s; ++x) {
                // The point in the square's texels, a texel's centre at whole numbers.
                const float px = (static_cast<float>(x) + 0.5f) / s - 0.5f;
                const float py = (static_cast<float>(y) + 0.5f) / s - 0.5f;
                const float white = letter_cover(l, px, py, s);
                const float edge = letter_cover(l, px - kEdge, py, s) * (1.0f - white);
                const float alpha = white + edge;

                std::uint8_t* o = out.pixels.data()
                                  + (static_cast<std::size_t>(at.row * kAtlasCell * s + y)
                                         * static_cast<std::size_t>(out.width)
                                     + static_cast<std::size_t>(at.col * kAtlasCell * s + x))
                                        * 4;
                // White is 255 and the edge 128 grey, mixed by their share; a clear texel has none.
                const float shade = alpha > 0.0f ? (255.0f * white + 128.0f * edge) / alpha : 0.0f;

                o[0] = o[1] = o[2] = static_cast<std::uint8_t>(std::lround(shade));
                o[3] = static_cast<std::uint8_t>(std::lround(alpha * kOpaque));
            }
        }
    }
}

// The glyph atlas as a dump shows it: glyph_atlas() with the font's tab (`wide`) and narrow key
// (`narrow`) drawn in the keys' boxes, and the glyphs keys are drawn from (`set`, none: the pixel
// art) in their squares, so a pack maker sees the keys and can change them.
std::shared_ptr<const renderer::sharp_cells::Picture> shown_atlas(
    const Key& wide, const Key& narrow, const std::uint8_t* palette, const GlyphSet* set
) {
    auto out = std::make_shared<renderer::sharp_cells::Picture>(*glyph_atlas());

    // The glyphs keys are drawn from, in place of the pixel art.
    if (set != nullptr) {
        draw_atlas_glyphs(*out, *set);
    }

    const int s = kGlyphAtlasScale;

    // The tab's box first, then the narrow key's beside it.
    for (const bool is_narrow : {false, true}) {
        const Key& key = is_narrow ? narrow : wide;
        Picture blank{};

        blank.x1 = is_narrow ? kNarrowX1 : kFaceX1;
        const std::vector<std::uint8_t> sharp = sharp_picture(blank, key, palette);
        const int left = (is_narrow ? kCellW : 0) * s;
        const int top = kAtlasKeysY * s;

        // Every texel of the key's box.
        for (int y = 0; y < kCellH * s; ++y) {
            // Across the row.
            for (int x = 0; x < kCellW * s; ++x) {
                // The sharp picture's pixel under this one's centre, and the texel's opacity.
                const int sx = (2 * x + 1) * kSharp / (2 * s);
                const int sy = (2 * y + 1) * kSharp / (2 * s);

                const std::uint8_t* from =
                    sharp.data() + static_cast<std::size_t>(sy * kCellW * kSharp + sx) * 3;
                const std::uint8_t texel =
                    key.cell[static_cast<std::size_t>(y / s)][static_cast<std::size_t>(x / s)];
                std::uint8_t* o =
                    out->pixels.data()
                    + (static_cast<std::size_t>(top + y) * static_cast<std::size_t>(out->width)
                       + static_cast<std::size_t>(left + x))
                          * 4;
                std::copy_n(from, 3, o);
                // Byte 3 of a palette entry is its alpha (assumed).
                o[3] = palette[entry_offset(texel) + 3u];
            }
        }
    }

    return out;
}

// The glyph atlas's texels before it is scaled: 0 clear, 1 white, 2 the grey edge, as on the keys.
using AtlasGrid = std::array<std::array<std::uint8_t, kAtlasWidth>, kAtlasHeight>;

// The atlas's glyphs in white: the text rows in the big letters, the arrows and the wheel's ways,
// and the mice.
AtlasGrid atlas_glyphs() {
    AtlasGrid grid{};

    // Draws a `w` x `h` picture centred in square `at` through walker `each`; called below.
    const auto draw = [&](AtlasCell at, int w, int h, auto each) {
        const int left = at.col * kAtlasCell + (kAtlasCell - (w + 1)) / 2;
        const int top = at.row * kAtlasCell + (kAtlasCell - h) / 2;
        each([&](int x, int y) {
            const auto row = static_cast<std::size_t>(top) + static_cast<std::size_t>(y);
            const auto col = static_cast<std::size_t>(left) + static_cast<std::size_t>(x);

            grid[row][col] = 1;
        });
    };

    // Every character of every text row, drawn from the big letters.
    for (std::size_t row = 0; row < kAtlasText.size(); ++row) {
        // Across the row.
        for (std::size_t col = 0; col < kAtlasText[row].size(); ++col) {
            const std::uint8_t* rows = glyph(kAtlasText[row][col], true);

            draw({static_cast<int>(col), static_cast<int>(row)}, 5, 7, [&](auto plot) {
                each_bit(rows, 5, 7, Turn::Up, plot);
            });
        }
    }

    // The four turns: the arrow keys' arrows and the wheel's ways.
    for (int t = 0; t < 4; ++t) {
        const auto turn = static_cast<Turn>(t);

        draw({kAtlasArrowCol + t, kAtlasArrowRow}, 7, 7, [&](auto plot) {
            each_bit(kArrow, 7, 7, turn, plot);
        });
        draw(
            {kAtlasWheelCol + t, kAtlasMouseRow},
            turned_w(5, 3, turn),
            turned_w(3, 5, turn),
            [&](auto plot) { each_bit(kWheelArrow, 5, 3, turn, plot); }
        );
    }

    // The mouse alone, then each button lit.
    for (int lit = 0; lit <= static_cast<int>(MouseLit::Side); ++lit) {
        draw({lit, kAtlasMouseRow}, 9, 10, [&](auto plot) {
            each_mouse_bit(static_cast<MouseLit>(lit), plot);
        });
    }

    return grid;
}

// Adds the grey edge to the right of the strokes of `grid`, as on the keys.
void add_atlas_edge(AtlasGrid& grid) {
    // Every row of the grid, on its own.
    for (auto& row : grid) {
        // Right to left, each texel but the first, which has nothing on its left.
        for (std::size_t x = row.size() - 1; x > 0; --x) {
            // A clear texel right of a white one turns grey.
            if (row[x] == 0 && row[x - 1] == 1) {
                row[x] = 2;
            }
        }
    }
}

// The atlas picture of `grid`, kGlyphAtlasScale times as big. The keys' own pictures stay clear: a
// pack that leaves them so keeps the game's tab.
std::shared_ptr<const renderer::sharp_cells::Picture> atlas_picture(const AtlasGrid& grid) {
    auto out = std::make_shared<renderer::sharp_cells::Picture>();

    out->width = kAtlasWidth * kGlyphAtlasScale;
    out->height = kAtlasHeight * kGlyphAtlasScale;
    out->pixels.resize(static_cast<std::size_t>(out->width * out->height) * 4);

    // Every texel of the atlas, from its grid cell.
    for (int y = 0; y < out->height; ++y) {
        // Across the row.
        for (int x = 0; x < out->width; ++x) {
            const std::uint8_t v = grid[static_cast<std::size_t>(y / kGlyphAtlasScale)]
                                       [static_cast<std::size_t>(x / kGlyphAtlasScale)];

            // A clear grid cell stays clear.
            if (v != 0) {
                // White is 255, the edge a middle grey of 128.
                const std::uint8_t shade = v == 1 ? 255 : 128;

                std::uint8_t* o =
                    out->pixels.data() + static_cast<std::size_t>(y * out->width + x) * 4;
                o[0] = o[1] = o[2] = shade;
                o[3] = kOpaque;  // as a dumped font is
            }
        }
    }

    return std::shared_ptr<const renderer::sharp_cells::Picture>(std::move(out));
}

// Each font's row of icon cells, as the port paints it before it goes into game memory.
using FontRows = std::array<std::vector<std::uint8_t>, kFontsMax>;

// Fills `keys` with each font's blank key. False when a font's tabs do not fit a plane: then none
// is painted.
bool blank_keys(const Fonts& f, std::array<Key, kFontsMax>& keys) {
    // Every font needs a blank key, or none is painted.
    for (int i = 0; i < f.count; ++i) {
        // A font whose tabs do not fit a plane cannot be painted.
        if (!blank_key(
                f.font[static_cast<std::size_t>(i)], f.palette, keys[static_cast<std::size_t>(i)]
            )) {
            return false;
        }
    }

    return true;
}

// Copies each font's row of cells into `rows` to paint into, and returns each font's page for the
// renderer, showing `shown` in a dump and drawing from `font`.
std::vector<renderer::sharp_cells::Page> start_pages(
    const Fonts& f,
    FontRows& rows,
    const std::shared_ptr<const renderer::sharp_cells::Picture>& shown,
    const std::shared_ptr<const renderer::sharp_cells::GlyphFont>& font
) {
    std::vector<renderer::sharp_cells::Page> pages(static_cast<std::size_t>(f.count));

    // A copy of each font's row of cells to paint into, and its page.
    for (int i = 0; i < f.count; ++i) {
        const std::uint8_t* from = row_of(f.font[static_cast<std::size_t>(i)], 0);

        rows[static_cast<std::size_t>(i)]
            .assign(from, from + static_cast<std::size_t>(kFontWidth) * kCellH);
        pages[static_cast<std::size_t>(i)] =
            {static_cast<int>(kFontWidth),
             static_cast<int>(kFontBytes / kFontWidth),
             kSharp,
             {},
             glyph_atlas(),
             shown,
             font};
    }

    return pages;
}

// The entry a key's texel `x`, `y` takes for picture value `v`: white and grey take the key's
// letter entries; the rest is the blank key.
std::uint8_t key_entry(const Key& key, std::uint8_t v, int x, int y) {
    // White.
    if (v == 1) {
        return key.white;
    }

    // The grey edge.
    if (v == 2) {
        return key.edge;
    }

    return key.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
}

// Paints `p` on `key` into the cell at column `u` of a font's row of cells `rows`, and returns the
// renderer's cell: the game's own texels, the painted ones, and the sharp pictures.
renderer::sharp_cells::Cell paint_cell(
    const Picture& p,
    const Key& key,
    std::uint8_t* rows,
    std::uint32_t u,
    const std::uint8_t* palette
) {
    renderer::sharp_cells::Cell cell{
        static_cast<int>(u), static_cast<int>(kRow), kCellW, kCellH, {}, {}, {}, {}, {}
    };
    cell.rgb.reserve(static_cast<std::size_t>(kCellW) * kCellH * 3);
    cell.game.reserve(static_cast<std::size_t>(kCellW) * kCellH * 4);

    // Every texel of the cell, row by row.
    for (int y = 0; y < kCellH; ++y) {
        std::uint8_t* row = rows + static_cast<std::size_t>(y) * kFontWidth + u;

        // Across the row.
        for (int x = 0; x < kCellW; ++x) {
            // The game's own texel, as the GS shows it (a pack's font is found by these).
            const std::uint8_t* own = palette + entry_offset(row[x]);

            cell.game.insert(cell.game.end(), own, own + 4);
            const std::uint8_t v = p[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];

            row[x] = key_entry(key, v, x, y);
            const std::uint8_t* e = palette + entry_offset(row[x]);

            cell.rgb.insert(cell.rgb.end(), e, e + 3);
        }
    }

    cell.sharp = sharp_picture(p, key, palette);
    // The key without its glyphs, for a texture pack's glyph atlas to draw them on.
    Picture blank{};

    blank.x1 = p.x1;
    cell.blank = sharp_picture(blank, key, palette);
    cell.glyphs = p.glyphs;

    return cell;
}

// Puts each font's painted row of cells `rows` into game memory.
void put_rows(const Fonts& f, const FontRows& rows) {
    // The painted rows go into game memory last, after the renderer has them.
    for (int i = 0; i < f.count; ++i) {
        std::memcpy(
            row_of(f.font[static_cast<std::size_t>(i)], 0),
            rows[static_cast<std::size_t>(i)].data(),
            static_cast<std::size_t>(kFontWidth) * kCellH
        );
    }
}

}  // namespace

std::shared_ptr<const renderer::sharp_cells::Picture> glyph_atlas() {
    static const std::shared_ptr<const renderer::sharp_cells::Picture> atlas = [] {
        AtlasGrid grid = atlas_glyphs();

        add_atlas_edge(grid);
        return atlas_picture(grid);
    }();

    return atlas;
}

bool find_fonts(
    std::uint8_t* memory,
    std::uint32_t ram,
    std::uint32_t bank_word,
    std::uint32_t table,
    Fonts& out
) {
    out = Fonts{};

    // The bank's word and the table's first four records must be inside RAM.
    if (memory == nullptr || bank_word + 4 > ram || table + 16u * (kFontsMax + 1) > ram) {
        return false;
    }

    std::uint32_t bank = 0;

    std::memcpy(&bank, memory + bank_word, 4);

    // A bank of 0 or past RAM is not loaded yet (assumed).
    if (bank == 0 || bank >= ram) {
        return false;
    }

    std::uint32_t palette = 0;

    // Each font's record, after the table's first.
    for (int f = 0; f < kFontsMax; ++f) {
        // A record is 16 bytes: +8 the texels' offset, +0xA the palette's (assumed).
        const std::uint32_t record = table + 16u * static_cast<std::uint32_t>(f + 1);
        std::uint16_t texels16 = 0;
        std::uint16_t clut16 = 0;

        std::memcpy(&texels16, memory + record + 8u, 2);
        std::memcpy(&clut16, memory + record + 0xAu, 2);

        // The third font is not loaded on the title's menus: its record is zero there.
        if (texels16 == 0 && clut16 == 0 && f >= 2) {
            break;
        }

        // The offsets are in quadwords of 16 bytes from the bank (assumed).
        const std::uint32_t texels = bank + texels16 * 16u;
        const std::uint32_t clut = bank + clut16 * 16u;

        // A font past RAM, or one with a palette of its own, is not the layout this reads.
        if (texels + kFontBytes > ram || clut + kPaletteBytes > ram || (f > 0 && clut != palette)) {
            return false;
        }

        out.font[static_cast<std::size_t>(out.count++)] = memory + texels;
        palette = clut;
    }

    out.palette = memory + palette;

    return out.count > 0;
}

std::uint32_t hash(const Fonts& f) {
    // FNV-1a, 32-bit: its offset basis here and its prime below.
    std::uint32_t h = 2166136261u;

    // Every font's row of icon cells goes into the hash.
    for (int i = 0; i < f.count; ++i) {
        // The cells' rows, each the whole font's width.
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            const std::uint8_t* row = row_of(f.font[static_cast<std::size_t>(i)], y);

            // Each texel, one byte.
            for (std::uint32_t u = 0; u < kFontWidth; ++u) {
                h = (h ^ row[u]) * 16777619u;
            }
        }
    }

    return h;
}

bool paint(const Fonts& f, const Labels& labels) {
    // No font, or no palette, leaves nothing to paint.
    if (f.count < 1 || f.palette == nullptr) {
        return false;
    }

    std::array<Key, kFontsMax> keys{};

    // Every font needs a blank key, or none is painted.
    if (!blank_keys(f, keys)) {
        return false;
    }

    // The keys' letters, from the game's flattest font when it has the game's layout.
    int set_font = -1;
    const std::unique_ptr<GlyphSet> set = game_font(f, set_font);
    const auto font = glyph_font(f, set_font, set.get());

    // The first font's keys, drawn in the atlas a dump shows (the narrow one as Cross has it).
    const auto shown = shown_atlas(
        keys[0], narrow_key(keys[0], row_of(f.font[0], 0) + kCellU[kCross]), f.palette, set.get()
    );
    // Each font's new rows of cells, and the renderer's sharp pictures of them.
    FontRows rows;
    std::vector<renderer::sharp_cells::Page> pages = start_pages(f, rows, shown, font);

    // Each cell with a label is painted.
    for (int c = 0; c < kCells; ++c) {
        const std::string& label = labels[static_cast<std::size_t>(c)];

        // An empty label keeps the game's icon.
        if (label.empty()) {
            continue;
        }

        // The game's round buttons and sticks are narrower than its shoulder tabs, and its text
        // follows them closer: a narrow key there.
        const bool narrow = c < L1 || c > R2;
        const Picture p = key_picture(label, narrow, set.get());
        const std::uint32_t u = kCellU[static_cast<std::size_t>(c)];

        // The same key in each font, on that font's blank key.
        for (int i = 0; i < f.count; ++i) {
            std::uint8_t* row = rows[static_cast<std::size_t>(i)].data();

            // A round button or stick gets the narrow key, with the cell's own texels past it.
            const Key key = narrow ? narrow_key(keys[static_cast<std::size_t>(i)], row + u)
                                   : keys[static_cast<std::size_t>(i)];

            pages[static_cast<std::size_t>(i)].cells.push_back(
                paint_cell(p, key, row, u, f.palette)
            );
        }
    }

    // The renderer knows the painted fonts before they are in memory, so it never draws them soft.
    renderer::sharp_cells::set(std::move(pages));
    put_rows(f, rows);

    return true;
}

void Painter::restore(const Fonts& f) {
    // Only fonts there both now and when saved have rows to put back.
    for (int i = 0; i < std::min(f.count, m_count); ++i) {
        const std::vector<std::uint8_t>& kept = m_cells[static_cast<std::size_t>(i)];

        // Each texel row of the cells.
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            std::memcpy(
                row_of(f.font[static_cast<std::size_t>(i)], y),
                kept.data() + static_cast<std::size_t>(y) * kFontWidth,
                kFontWidth
            );
        }
    }

    m_painted = false;
    renderer::sharp_cells::set({});
}

void Painter::update(const Fonts& f, const Labels& labels) {
    // With no fonts loaded there is nothing to paint or put back.
    if (f.count < 1) {
        return;
    }

    // The keyboard and mouse are in use when any label is set.
    const bool want =
        std::any_of(labels.begin(), labels.end(), [](const std::string& l) { return !l.empty(); });

    // The game (a level loaded) or another mod changed them since: the port does not put them back.
    if (m_painted && (hash(f) != m_hash || f.count != m_count)) {
        m_painted = false;
    }

    // Back on the gamepad: the game's icons go back.
    if (!want) {
        // Only cells this painted are put back.
        if (m_painted) {
            restore(f);
        }

        return;
    }

    // Nothing changed since the last paint.
    if (m_painted && labels == m_labels) {
        return;
    }

    // New labels go over the game's cells, so those go back first.
    if (m_painted) {
        restore(f);
    }

    m_count = f.count;

    // Keep each font's row of cells to put back later.
    for (int i = 0; i < f.count; ++i) {
        std::vector<std::uint8_t>& kept = m_cells[static_cast<std::size_t>(i)];

        kept.resize(static_cast<std::size_t>(kFontWidth) * kCellH);

        // Each texel row of the cells.
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            std::memcpy(
                kept.data() + static_cast<std::size_t>(y) * kFontWidth,
                row_of(f.font[static_cast<std::size_t>(i)], y),
                kFontWidth
            );
        }
    }

    // Only a paint that worked is remembered as painted.
    if (paint(f, labels)) {
        m_painted = true;
        m_hash = hash(f);
        m_labels = labels;
    }
}

}  // namespace openrac::key_prompts
