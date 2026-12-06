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

constexpr std::uint32_t kRow = 96;
constexpr int kCellW = 24, kCellH = 16;
// Where each cell starts along the row (the "oe" glyph sits between the buttons and the sticks).
constexpr std::array<std::uint32_t, kCells> kCellU = {0, 24, 48, 72, 96, 120, 144, 168, 208, 232};
// The shoulder tabs' face inside a cell: x 4..22, y 3..13 (the tab's border around it).
constexpr int kFaceX0 = 4, kFaceX1 = 23, kFaceY0 = 3, kFaceY1 = 14;
// A narrow key, where the game's icon is a round button or a stick: the tab with four columns of its
// middle taken out, so it ends (x 19) where the round icon does and the text after it keeps its gap.
constexpr int kNarrowCut = 10, kNarrowLess = 4, kNarrowX1 = kFaceX1 - kNarrowLess;

// clang-format off
// A glyph: its character and its rows' bits, the leftmost pixel the highest of the glyph's width.
struct Big {
    char c;
    std::uint8_t rows[7];
};
struct Small {
    char c;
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

std::uint8_t* row_of(std::uint8_t* font, std::uint32_t y) {
    return font + (kRow + y) * kFontWidth;
}

// The game's fonts hold a glyph in each 16 x 16 cell: A-M on the top row, N-Z on the next, the
// small letters on the two after, then 0-9 (Ratchet & Clank and Going Commando).
constexpr int kGlyphCell = 16;
constexpr int kGlyphArea = kGlyphCell * kGlyphCell;
// The glyphs taken from the game: A-Z, then 0-9.
constexpr int kGameGlyphs = 36;
constexpr int kLetters = 26;
constexpr int kDigitsRow = 4;
// The capitals are as tall as the old 5 x 7 letters (7 rows), or 5 rows on a two-line key.
constexpr int kCapBig = 7, kCapSmall = 5;
// Glyph texels between two letters, as the game's own text has them.
constexpr float kLetterGap = 2.0f;

// The game's own letters and digits, from one of its fonts: each glyph's opacity (0 to 1) in its
// cell, its ink's left column and the column past its right, and the rows of the capitals' top and
// the one past their foot.
struct GameFont {
    std::array<std::array<float, kGlyphArea>, kGameGlyphs> alpha{};
    std::array<int, kGameGlyphs> left{}, right{};
    int cap_top = 0, cap_bottom = 0;
};

// A game glyph drawn in a cell: its opacity, and where its cell's top left goes (cell texels), at
// `scale` cell texels a glyph texel.
struct Letter {
    const std::array<float, kGlyphArea>* alpha = nullptr;
    float x = 0.0f, y = 0.0f, scale = 1.0f;
};

// A cell's picture: 0 the key's face, 1 white, 2 the letters' grey edge; the face's left and right
// end (x1 past it): a tab's, or a narrow key's; and the glyph atlas's parts drawn in it, in order.
// The game's letters drawn in it, and the texels they made white.
struct Picture : std::array<std::array<std::uint8_t, kCellW>, kCellH> {
    int x0 = kFaceX0;
    int x1 = kFaceX1;
    std::vector<renderer::sharp_cells::Glyph> glyphs;
    std::vector<Letter> letters;
    std::array<std::array<bool, kCellW>, kCellH> lettered{};
};

// Which game glyph a character is (GameFont), or -1 for one the game's letters do not have.
int game_glyph(char c) {
    // Only capitals and digits: key names are written in capitals.
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= '0' && c <= '9') {
        return kLetters + (c - '0');
    }
    return -1;
}

// The opacity of letter `l` at the point `px`, `py` (cell texels, a texel's centre at whole
// numbers), read linearly between its glyph's texels.
float letter_alpha(const Letter& l, float px, float py) {
    const float gx = (px + 0.5f - l.x) / l.scale - 0.5f, gy = (py + 0.5f - l.y) / l.scale - 0.5f;
    const int x0 = static_cast<int>(std::floor(gx)), y0 = static_cast<int>(std::floor(gy));
    const float fx = gx - static_cast<float>(x0), fy = gy - static_cast<float>(y0);
    const auto at = [&](int x, int y) {
        // Past the glyph's cell is clear.
        if (x < 0 || y < 0 || x >= kGlyphCell || y >= kGlyphCell) {
            return 0.0f;
        }
        return (*l.alpha)[static_cast<std::size_t>(y * kGlyphCell + x)];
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
constexpr int kAtlasKeysY = 6 * kAtlasCell;
constexpr int kAtlasWidth = kAtlasCols * kAtlasCell;
constexpr int kAtlasHeight = kAtlasKeysY + kCellH;
// The rows of characters; "\x01".."\x04" are the signs of return, shift, backspace and space.
constexpr std::array<std::string_view, 5> kAtlasText =
    {"ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "0123456789", "-=[]\\/#;'`,.*+", "\x01\x02\x03\x04"};
// Row 4 goes on with the arrow keys' arrows (up, right, down, left); row 5 holds the mouse (alone,
// then each button lit: left, right, middle, side) and the wheel's ways (up, right, down, left).
constexpr int kAtlasArrowCol = 4, kAtlasArrowRow = 4, kAtlasMouseRow = 5, kAtlasWheelCol = 5;
// The row of a square where a letter's capitals start, as the 5 x 7 letters' do.
constexpr int kAtlasCapTop = (kAtlasCell - kCapBig) / 2;

// Where a glyph's square is in the atlas (texels).
struct AtlasCell {
    int col = 0, row = 0;
};

std::optional<AtlasCell> atlas_char(char c) {
    for (std::size_t row = 0; row < kAtlasText.size(); ++row) {
        if (const std::size_t col = kAtlasText[row].find(c); col != std::string_view::npos) {
            return AtlasCell{static_cast<int>(col), static_cast<int>(row)};
        }
    }
    return std::nullopt;
}

// A glyph of `w` x `h` bits drawn with its top left at `left`, `top` (`scale` times its atlas
// size): its atlas square, drawn so the glyph's box (with its grey edge) is where the cell's is.
void place(Picture& p, AtlasCell at, int w, int h, float left, float top, float scale) {
    const int ox = (kAtlasCell - (w + 1)) / 2, oy = (kAtlasCell - h) / 2;
    constexpr int s = kGlyphAtlasScale;
    p.glyphs.push_back(
        {at.col * kAtlasCell * s,
         at.row * kAtlasCell * s,
         kAtlasCell * s,
         kAtlasCell * s,
         left - static_cast<float>(ox) * scale,
         top - static_cast<float>(oy) * scale,
         kAtlasCell * scale,
         kAtlasCell * scale}
    );
}

void put(Picture& p, int x, int y, std::uint8_t v) {
    if (x >= p.x0 && x < p.x1 && y >= kFaceY0 && y < kFaceY1) {
        p[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = v;
    }
}

// A picture of `w` x `h` (rows of bits, the leftmost pixel the highest), turned, its top left at
// `left`, `top`.
template <class Plot>
void each_bit(const std::uint8_t* rows, int w, int h, Turn turn, Plot plot) {
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (((rows[y] >> (w - 1 - x)) & 1u) == 0) {
                continue;
            }
            int px = x, py = y;
            switch (turn) {
                case Turn::Up:
                    break;
                case Turn::Down:
                    py = h - 1 - y;
                    break;
                case Turn::Right:
                    px = h - 1 - y;
                    py = x;
                    break;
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

void draw_bits(Picture& p, int left, int top, const std::uint8_t* rows, int w, int h, Turn turn) {
    each_bit(rows, w, h, turn, [&](int x, int y) { put(p, left + x, top + y, 1); });
}

// The mouse, 9 x 10, with a part lit.
template <class Plot>
void each_mouse_bit(MouseLit lit, Plot plot) {
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 9; ++x) {
            if ((kMouse[static_cast<std::size_t>(y)] >> (8 - x)) & 1u) {
                plot(x, y);
            }
        }
    }
    // The side buttons sit under the thumb, low on the left.
    if (lit == MouseLit::Side) {
        for (int y = 5; y <= 6; ++y) {
            for (int x = 1; x <= 2; ++x) {
                plot(x, y);
            }
        }
        return;
    }
    const int from = lit == MouseLit::Left ? 1 : lit == MouseLit::Right ? 5 : 3;
    if (lit != MouseLit::None) {
        for (int y = 1; y <= 3; ++y) {
            for (int x = from; x < from + 3; ++x) {
                plot(x, y);
            }
        }
    }
}

void draw_mouse(Picture& p, int left, int top, MouseLit lit) {
    each_mouse_bit(lit, [&](int x, int y) { put(p, left + x, top + y, 1); });
    place(
        p,
        {static_cast<int>(lit), kAtlasMouseRow},
        9,
        10,
        static_cast<float>(left),
        static_cast<float>(top),
        1.0f
    );
}

const std::uint8_t* glyph(char c, bool big) {
    if (big) {
        for (const Big& g : kBig) {
            if (g.c == c) {
                return g.rows;
            }
        }
    } else {
        for (const Small& g : kSmall) {
            if (g.c == c) {
                return g.rows;
            }
        }
    }
    return nullptr;
}

// One line of text, centred across the face, its top at `top`.
void draw_line(Picture& p, std::string_view text, bool big, int top) {
    const int w = big ? 5 : 3, h = big ? 7 : 5, advance = w + 1;
    const int n = std::min(static_cast<int>(text.size()), (p.x1 - p.x0 + 1) / advance);
    const int left = (p.x0 + p.x1 - (n * advance - 1)) / 2;
    for (int i = 0; i < n; ++i) {
        const char c = text[static_cast<std::size_t>(i)];
        if (const std::uint8_t* rows = glyph(c, big)) {
            draw_bits(p, left + i * advance, top, rows, w, h, Turn::Up);
        }
        // The atlas has the large letters: a small one is drawn from it as tall as the small font.
        if (const auto at = atlas_char(c)) {
            const float scale = big ? 1.0f : 5.0f / 7.0f;
            // Centred on the small letter's box.
            const float shift = big ? 0.0f : (5.0f * scale - 3.0f) / 2.0f;
            place(
                p,
                *at,
                5,
                7,
                static_cast<float>(left + i * advance) - shift,
                static_cast<float>(top),
                scale
            );
        }
    }
}

// The atlas square of game letter `g` laid over the letter `l` as the key draws it: shown_atlas
// draws the letter in its square kCapBig rows tall, its capitals' top at row kAtlasCapTop, its
// ink centred.
void place_letter(Picture& p, AtlasCell at, const GameFont& font, int g, const Letter& l) {
    const auto cap = static_cast<float>(font.cap_bottom - font.cap_top);
    const float atlas_scale = static_cast<float>(kCapBig) / cap;
    const float key_per_atlas = l.scale / atlas_scale;
    const auto ink = static_cast<float>(font.right[g] - font.left[g]);
    const float atlas_left = (kAtlasCell - ink * atlas_scale) / 2.0f;
    const float key_left = l.x + static_cast<float>(font.left[g]) * l.scale;
    const float key_top = l.y + static_cast<float>(font.cap_top) * l.scale;
    constexpr int s = kGlyphAtlasScale;
    p.glyphs.push_back(
        {at.col * kAtlasCell * s,
         at.row * kAtlasCell * s,
         kAtlasCell * s,
         kAtlasCell * s,
         key_left - atlas_left * key_per_atlas,
         key_top - static_cast<float>(kAtlasCapTop) * key_per_atlas,
         kAtlasCell * key_per_atlas,
         kAtlasCell * key_per_atlas}
    );
}

// One line of the game's letters, its capitals `cap` rows tall from row `top`, centred across the
// face; a line too wide for the face is drawn smaller about the same middle.
void draw_font_line(Picture& p, const GameFont& font, std::string_view text, int cap, int top) {
    const auto cap_rows = static_cast<float>(font.cap_bottom - font.cap_top);
    float ink = 0.0f;
    for (const char c : text) {
        const int g = game_glyph(c);
        ink += static_cast<float>(font.right[g] - font.left[g]);
    }
    const float gaps = kLetterGap * static_cast<float>(text.size() - 1);
    // One column past the face's end is kept for the grey edge.
    const auto room = static_cast<float>(p.x1 - p.x0 - 1);
    const float scale = std::min(static_cast<float>(cap) / cap_rows, room / (ink + gaps));
    const float y = static_cast<float>(top) + (static_cast<float>(cap) - cap_rows * scale) / 2.0f
                    - static_cast<float>(font.cap_top) * scale;
    float x = (static_cast<float>(p.x0 + p.x1 - 1) - (ink + gaps) * scale) / 2.0f;
    for (const char c : text) {
        const int g = game_glyph(c);
        const Letter l{
            &font.alpha[static_cast<std::size_t>(g)],
            x - static_cast<float>(font.left[g]) * scale,
            y,
            scale
        };
        p.letters.push_back(l);
        // The game's texels: white where the letter covers half the texel.
        for (int ty = kFaceY0; ty < kFaceY1; ++ty) {
            for (int tx = p.x0; tx < p.x1; ++tx) {
                // A texel mostly outside the letter stays the face.
                if (letter_alpha(l, static_cast<float>(tx), static_cast<float>(ty)) < 0.5f) {
                    continue;
                }
                put(p, tx, ty, 1);
                p.lettered[static_cast<std::size_t>(ty)][static_cast<std::size_t>(tx)] = true;
            }
        }
        place_letter(p, *atlas_char(c), font, g, l);
        x += (static_cast<float>(font.right[g] - font.left[g]) + kLetterGap) * scale;
    }
}

// Whether `text` is drawn in the game's letters: all of it capitals and digits, with a font.
bool in_game_font(const GameFont* font, std::string_view text) {
    return font != nullptr && !text.empty()
           && std::all_of(text.begin(), text.end(), [](char c) { return game_glyph(c) >= 0; });
}

// Few letters in the large font, more in the small one, two lines ("NUM\n4") in the small one
// one above the other; what does not fit is left out. Capitals and digits come from the game's
// font when there is one (`font`), as tall as the large or small letters.
void draw_text(Picture& p, std::string_view text, const GameFont* font) {
    const std::size_t split = text.find('\n');
    if (split != std::string_view::npos) {
        for (const auto& [line, top] :
             {std::pair{text.substr(0, split), kFaceY0},
              std::pair{text.substr(split + 1), kFaceY1 - kCapSmall}}) {
            // A line with signs keeps the small pixel letters.
            if (in_game_font(font, line)) {
                draw_font_line(p, *font, line, kCapSmall, top);
            } else {
                draw_line(p, line, false, top);
            }
        }
        return;
    }
    if (in_game_font(font, text)) {
        draw_font_line(p, *font, text, kCapBig, (kFaceY0 + kFaceY1 - kCapBig) / 2);
        return;
    }
    // The large letters when they fit the face (up to 3 on a tab, 2 on a narrow key).
    const bool big = static_cast<int>(text.size()) * 6 - 1 <= p.x1 - p.x0;
    draw_line(p, text, big, (kFaceY0 + kFaceY1 - (big ? 7 : 5)) / 2);
}

// What a cell shows for `label` (Labels), on a tab or a narrow key; its capitals and digits from
// `font` (none: the pixel letters).
Picture key_picture(const std::string& label, bool narrow, const GameFont* font) {
    Picture p{};
    p.x1 = narrow ? kNarrowX1 : kFaceX1;
    // The key's own picture first, in place of the game's when a pack draws one, then its glyphs.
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
    const int top = (kFaceY0 + kFaceY1 - 10) / 2;
    // The mouse alone, or a button of it lit.
    const auto mouse_only = [&](MouseLit lit) {
        draw_mouse(p, (p.x0 + p.x1 - 9) / 2, top, lit);
    };
    // The mouse on the left, the way it goes on the right.
    const auto mouse_way = [&](MouseLit lit, Turn turn) {
        const int left = narrow ? p.x0 : 6;
        draw_mouse(p, left, top, lit);
        const bool across = turn == Turn::Left || turn == Turn::Right;
        const int ax = left + (across ? 11 : 10), ay = top + (across ? 2 : 3);
        draw_bits(p, ax, ay, kWheelArrow, 5, 3, turn);
        place(
            p,
            {kAtlasWheelCol + static_cast<int>(turn), kAtlasMouseRow},
            turned_w(5, 3, turn),
            turned_w(3, 5, turn),
            static_cast<float>(ax),
            static_cast<float>(ay),
            1.0f
        );
    };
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
        const Turn turn = label == "ArrowUp"     ? Turn::Up
                          : label == "ArrowDown" ? Turn::Down
                          : label == "ArrowLeft" ? Turn::Left
                                                 : Turn::Right;
        const int ax = (p.x0 + p.x1 - 7) / 2, ay = (kFaceY0 + kFaceY1 - 7) / 2;
        draw_bits(p, ax, ay, kArrow, 7, 7, turn);
        place(
            p,
            {kAtlasArrowCol + static_cast<int>(turn), kAtlasArrowRow},
            7,
            7,
            static_cast<float>(ax),
            static_cast<float>(ay),
            1.0f
        );
    } else {
        draw_text(
            p,
            narrow ? openrac::keys::narrow_icon_label(label) : openrac::keys::icon_label(label),
            font
        );
    }
    // The game's letters have a grey edge to their right.
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        for (int x = p.x1 - 1; x > p.x0; --x) {
            auto& row = p[static_cast<std::size_t>(y)];
            if (row[static_cast<std::size_t>(x)] == 0
                && row[static_cast<std::size_t>(x - 1)] == 1) {
                row[static_cast<std::size_t>(x)] = 2;
            }
        }
    }
    return p;
}

// The colour of a palette entry, and its sum of red, green and blue.
struct Rgb {
    double r = 0.0, g = 0.0, b = 0.0;
};

Rgb rgb(const std::uint8_t* palette, std::uint8_t i) {
    const std::uint8_t* e = palette + csm1(i) * 4u;
    return {static_cast<double>(e[0]), static_cast<double>(e[1]), static_cast<double>(e[2])};
}

// Alpha 0x80 is opaque, as the GS reads it.
constexpr std::uint8_t kOpaque = 0x80;

// Whether palette entry `i` is drawn opaque.
bool opaque(const std::uint8_t* palette, std::uint8_t i) {
    return palette[csm1(i) * 4u + 3u] >= kOpaque;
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
    if (g < kLetters) {
        return {(g - kLetters / 2) * kGlyphCell, kGlyphCell};
    }
    return {(g - kLetters) * kGlyphCell, kDigitsRow * kGlyphCell};
}

// The capitals and digits of `font`, and how flat its letters are (`flat`: the share of their
// texels at full opacity); none when a cell holds no letter (a font laid out otherwise).
std::optional<GameFont> read_font(
    const std::uint8_t* font, const std::uint8_t* palette, double& flat
) {
    GameFont out;
    int ink = 0, full = 0;
    for (int g = 0; g < kGameGlyphs; ++g) {
        const auto [u, v] = glyph_cell(g);
        int left = kGlyphCell, right = 0, count = 0;
        for (int y = 0; y < kGlyphCell; ++y) {
            for (int x = 0; x < kGlyphCell; ++x) {
                const std::uint8_t a = palette[csm1(font[(v + y) * kFontWidth + u + x]) * 4u + 3u];
                const float alpha = static_cast<float>(std::min(a, kOpaque)) / kOpaque;
                out.alpha[static_cast<std::size_t>(g)]
                         [static_cast<std::size_t>(y * kGlyphCell + x)] = alpha;
                ink += a > 0 ? 1 : 0;
                full += a >= kOpaque ? 1 : 0;
                // Only the letter's body counts for its width, not its soft rim.
                if (alpha >= 0.5f) {
                    left = std::min(left, x);
                    right = std::max(right, x + 1);
                    ++count;
                }
            }
        }
        // An empty cell, or one mostly filled, is not a letter.
        if (count < kMinInk || count > kGlyphArea / 2) {
            return std::nullopt;
        }
        out.left[static_cast<std::size_t>(g)] = left;
        out.right[static_cast<std::size_t>(g)] = right;
    }
    // The capitals' top and foot: E's, which has neither a rim above nor a tail below.
    const auto& e = out.alpha[static_cast<std::size_t>('E' - 'A')];
    out.cap_top = kGlyphCell;
    for (int y = 0; y < kGlyphCell; ++y) {
        for (int x = 0; x < kGlyphCell; ++x) {
            // A row with E's body in it.
            if (e[static_cast<std::size_t>(y * kGlyphCell + x)] >= 0.5f) {
                out.cap_top = std::min(out.cap_top, y);
                out.cap_bottom = std::max(out.cap_bottom, y + 1);
            }
        }
    }
    flat = static_cast<double>(full) / static_cast<double>(std::max(ink, 1));
    return out.cap_bottom - out.cap_top >= kMinCap ? std::optional<GameFont>(out) : std::nullopt;
}

// The game's letters from its flattest font: the one whose letters have one opacity, without a
// gradient (Ratchet & Clank's second font). None when no font has the game's layout.
std::optional<GameFont> game_font(const Fonts& f) {
    std::optional<GameFont> best;
    double best_flat = -1.0;
    for (int i = 0; i < f.count; ++i) {
        double flat = 0.0;
        auto font = read_font(f.font[static_cast<std::size_t>(i)], f.palette, flat);
        // A font with letters, flatter than the ones before.
        if (font && flat > best_flat) {
            best = std::move(font);
            best_flat = flat;
        }
    }
    return best;
}

double distance(Rgb a, Rgb b) {
    return std::fabs(a.r - b.r) + std::fabs(a.g - b.g) + std::fabs(a.b - b.b);
}

// A font's blank key: its L1 tab with the letters taken out, and the entries its letters take.
struct Key {
    std::array<std::array<std::uint8_t, kCellW>, kCellH> cell{};
    std::uint8_t white = 0;
    std::uint8_t edge = 0;
    double plane[3][3] = {};  // the face's shading: per channel, c0 + c1 x + c2 y
};

// The shoulder tabs' shading is a plane in x and y: fitted to the texels the four tabs (L1, L2, R1,
// R2) agree on, then every face texel far from it takes the tabs' entry nearest the plane's colour.
bool blank_key(const std::uint8_t* font, const std::uint8_t* palette, Key& out) {
    const auto tab = [&](int t, int x, int y) {
        return font
            [(kRow + static_cast<std::uint32_t>(y)) * kFontWidth + kCellU[L1 + t]
             + static_cast<std::uint32_t>(x)];
    };
    // The normal equations of a least-squares plane c0 + c1 x + c2 y, one per colour channel.
    double m[3][3] = {};
    double v[3][3] = {};
    std::array<bool, 256> used{};
    int samples = 0;
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        for (int x = kFaceX0; x < kFaceX1; ++x) {
            double lo = 1e9, hi = -1e9;
            for (int t = 0; t < 4; ++t) {
                const Rgb c = rgb(palette, tab(t, x, y));
                lo = std::min(lo, c.r + c.g + c.b);
                hi = std::max(hi, c.r + c.g + c.b);
            }
            // The letters are bright: a texel bright in all four is a stroke they share.
            if (hi - lo >= 15.0 || hi >= 330.0) {
                continue;
            }
            const std::uint8_t i = tab(0, x, y);
            const Rgb c = rgb(palette, i);
            const double a[3] = {1.0, static_cast<double>(x), static_cast<double>(y)};
            const double ch[3] = {c.r, c.g, c.b};
            for (int r = 0; r < 3; ++r) {
                for (int k = 0; k < 3; ++k) {
                    m[r][k] += a[r] * a[k];
                    v[k][r] += a[r] * ch[k];
                }
            }
            used[i] = true;
            ++samples;
        }
    }
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1])
                       - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
                       + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (samples < 40 || std::fabs(det) < 1e-6) {
        return false;
    }
    // Cramer's rule for each channel.
    double coef[3][3] = {};
    for (int k = 0; k < 3; ++k) {
        for (int col = 0; col < 3; ++col) {
            double a[3][3];
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    a[r][c] = c == col ? v[k][r] : m[r][c];
                }
            }
            coef[k][col] = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
                            - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                            + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
                           / det;
        }
    }
    std::memcpy(out.plane, coef, sizeof coef);
    // The letters' white: the brightest entry of the L1 tab; their edge: the tab's entry nearest a
    // middle grey. Both opaque: the clear texels around the tab are grey too, and would leave a
    // hole in the key.
    double brightest = -1.0, edge_off = 1e9;
    for (int y = 0; y < kCellH; ++y) {
        for (int x = 0; x < kCellW; ++x) {
            const std::uint8_t i = tab(0, x, y);
            out.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = i;
            // A clear texel is no colour of the key's.
            if (!opaque(palette, i)) {
                continue;
            }
            const Rgb c = rgb(palette, i);
            if (c.r + c.g + c.b > brightest) {
                brightest = c.r + c.g + c.b;
                out.white = i;
            }
            if (distance(c, {128.0, 128.0, 128.0}) < edge_off) {
                edge_off = distance(c, {128.0, 128.0, 128.0});
                out.edge = i;
            }
        }
    }
    for (int y = kFaceY0; y < kFaceY1; ++y) {
        for (int x = kFaceX0; x < kFaceX1; ++x) {
            const Rgb want{
                coef[0][0] + coef[0][1] * x + coef[0][2] * y,
                coef[1][0] + coef[1][1] * x + coef[1][2] * y,
                coef[2][0] + coef[2][1] * x + coef[2][2] * y
            };
            auto& texel = out.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
            if (distance(rgb(palette, texel), want) <= 24.0) {
                continue;
            }
            double best = 1e9;
            for (int i = 0; i < 256; ++i) {
                const double d = distance(rgb(palette, static_cast<std::uint8_t>(i)), want);
                if (used[static_cast<std::size_t>(i)] && d < best) {
                    best = d;
                    texel = static_cast<std::uint8_t>(i);
                }
            }
        }
    }
    return true;
}

// A font's narrow key for the cell whose own texels are `own` (a row of the font at the cell's left):
// the tab without kNarrowLess columns of its middle, its shading squeezed to match, then the cell's
// own texels past it (where the game's round icon leaves them empty).
Key narrow_key(const Key& wide, const std::uint8_t* own) {
    Key k = wide;
    for (int y = 0; y < kCellH; ++y) {
        auto& row = k.cell[static_cast<std::size_t>(y)];
        const auto& from = wide.cell[static_cast<std::size_t>(y)];
        for (int x = kNarrowCut; x < kCellW; ++x) {
            row[static_cast<std::size_t>(x)] =
                x + kNarrowLess < kCellW
                    ? from[static_cast<std::size_t>(x + kNarrowLess)]
                    : own[static_cast<std::size_t>(y) * kFontWidth + static_cast<std::size_t>(x)];
        }
    }
    // The same shading from the face's left end to its right one, over the shorter face.
    const double squeeze = static_cast<double>(kFaceX1 - kFaceX0) / (kNarrowX1 - kFaceX0);
    for (auto& channel : k.plane) {
        channel[0] += channel[1] * kFaceX0 * (1.0 - squeeze);
        channel[1] *= squeeze;
    }
    return k;
}

// How many times as big the sharp picture of a cell is: enough for a 4K screen (2160 lines over the
// game's 448).
constexpr int kSharp = 6;

// How much of a sharp pixel at `px`, `py` (in texels, a texel's centre at whole numbers) the white
// strokes of `white` cover: each white texel a dot one texel wide, joined to its white neighbours
// by strokes as wide (across a corner only where no side joins them), and a square of four white
// texels filled; smooth over one sharp pixel at the edge.
float stroke_cover(const std::array<std::array<bool, kCellW>, kCellH>& white, float px, float py) {
    const auto on = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < kCellW && y < kCellH
               && white[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
    };
    // The distance from a point to the segment from (ax, ay) to (bx, by).
    const auto segment = [&](float ax, float ay, float bx, float by) {
        const float dx = bx - ax, dy = by - ay;
        const float t =
            std::clamp(((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
        return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
    };
    float d = 2.0f;
    const int cx = static_cast<int>(std::floor(px)), cy = static_cast<int>(std::floor(py));
    for (int y = cy - 1; y <= cy + 1; ++y) {
        for (int x = cx - 1; x <= cx + 1; ++x) {
            if (!on(x, y)) {
                continue;
            }
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            d = std::min(d, std::hypot(px - fx, py - fy));
            if (on(x + 1, y)) {
                d = std::min(d, segment(fx, fy, fx + 1.0f, fy));
            }
            if (on(x, y + 1)) {
                d = std::min(d, segment(fx, fy, fx, fy + 1.0f));
            }
            if (on(x + 1, y + 1) && !on(x + 1, y) && !on(x, y + 1)) {
                d = std::min(d, segment(fx, fy, fx + 1.0f, fy + 1.0f));
            }
            if (on(x - 1, y + 1) && !on(x - 1, y) && !on(x, y + 1)) {
                d = std::min(d, segment(fx, fy, fx - 1.0f, fy + 1.0f));
            }
            if (on(x + 1, y) && on(x, y + 1) && on(x + 1, y + 1) && px >= fx && px <= fx + 1.0f
                && py >= fy && py <= fy + 1.0f) {
                d = 0.0f;
            }
        }
    }
    return std::clamp((0.5f - d) * static_cast<float>(kSharp) + 0.5f, 0.0f, 1.0f);
}

// How much of the point `px`, `py` (cell texels) the game letters of `p` cover, in a picture
// kSharp times as big.
float letters_cover(const Picture& p, float px, float py) {
    float cover = 0.0f;
    for (const Letter& l : p.letters) {
        cover = std::max(cover, letter_cover(l, px, py, kSharp));
    }
    return cover;
}

// A cell's picture kSharp times as big (RGB): the key's face shaded smoothly, the tab around it
// scaled up from its texels, and the strokes and their grey edge drawn sharp.
std::vector<std::uint8_t> sharp_picture(
    const Picture& p, const Key& key, const std::uint8_t* palette
) {
    std::array<std::array<bool, kCellW>, kCellH> white{};
    std::array<std::array<Rgb, kCellW>, kCellH> under{};
    for (int y = 0; y < kCellH; ++y) {
        for (int x = 0; x < kCellW; ++x) {
            const auto sy = static_cast<std::size_t>(y), sx = static_cast<std::size_t>(x);
            white[sy][sx] = p[sy][sx] == 1 && !p.lettered[sy][sx];
            const bool face = x >= p.x0 && x < p.x1 && y >= kFaceY0 && y < kFaceY1;
            const auto plane = [&](int k) {
                return std::clamp(
                    key.plane[k][0] + key.plane[k][1] * x + key.plane[k][2] * y, 0.0, 255.0
                );
            };
            under[sy][sx] =
                face ? Rgb{plane(0), plane(1), plane(2)} : rgb(palette, key.cell[sy][sx]);
        }
    }
    const Rgb light = rgb(palette, key.white), edge = rgb(palette, key.edge);
    const int w = kCellW * kSharp, h = kCellH * kSharp;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(w * h * 3));
    for (int y = 0; y < h; ++y) {
        const float py = (static_cast<float>(y) + 0.5f) / kSharp - 0.5f;
        for (int x = 0; x < w; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / kSharp - 0.5f;
            // The texels under the strokes, as the linear filter reads them.
            const int x0 = static_cast<int>(std::floor(px)), y0 = static_cast<int>(std::floor(py));
            const double fx = px - static_cast<float>(x0), fy = py - static_cast<float>(y0);
            const auto at = [&](int tx, int ty) {
                return under[static_cast<std::size_t>(std::clamp(ty, 0, kCellH - 1))]
                            [static_cast<std::size_t>(std::clamp(tx, 0, kCellW - 1))];
            };
            const Rgb a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1),
                      d = at(x0 + 1, y0 + 1);
            const auto mix = [](double u, double v, double t) {
                return u + (v - u) * t;
            };
            Rgb colour{
                mix(mix(a.r, b.r, fx), mix(c.r, d.r, fx), fy),
                mix(mix(a.g, b.g, fx), mix(c.g, d.g, fx), fy),
                mix(mix(a.b, b.b, fx), mix(c.b, d.b, fx), fy)
            };
            // The grey edge: the strokes one texel to the right, under the strokes themselves.
            const double strokes = std::max(stroke_cover(white, px, py), letters_cover(p, px, py));
            const double shade = std::min<double>(
                std::max(stroke_cover(white, px - 1.0f, py), letters_cover(p, px - 1.0f, py)),
                px <= static_cast<float>(p.x1) - 0.5f ? 1.0 : 0.0
            );
            colour =
                {mix(colour.r, edge.r, shade),
                 mix(colour.g, edge.g, shade),
                 mix(colour.b, edge.b, shade)};
            colour =
                {mix(colour.r, light.r, strokes),
                 mix(colour.g, light.g, strokes),
                 mix(colour.b, light.b, strokes)};
            std::uint8_t* o = out.data() + static_cast<std::size_t>((y * w + x) * 3);
            o[0] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.r, 0.0, 255.0)));
            o[1] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.g, 0.0, 255.0)));
            o[2] = static_cast<std::uint8_t>(std::lround(std::clamp(colour.b, 0.0, 255.0)));
        }
    }
    return out;
}

// The game's capitals and digits drawn in their atlas squares over the pixel letters, white with
// a grey edge on clear, as place_letter() lays them over a key.
void draw_atlas_letters(renderer::sharp_cells::Picture& out, const GameFont& font) {
    constexpr int s = kGlyphAtlasScale;
    const float scale =
        static_cast<float>(kCapBig) / static_cast<float>(font.cap_bottom - font.cap_top);
    for (int g = 0; g < kGameGlyphs; ++g) {
        const char c =
            g < kLetters ? static_cast<char>('A' + g) : static_cast<char>('0' + g - kLetters);
        const AtlasCell at = *atlas_char(c);
        const auto ink = static_cast<float>(font.right[g] - font.left[g]);
        const Letter l{
            &font.alpha[static_cast<std::size_t>(g)],
            (kAtlasCell - ink * scale) / 2.0f - static_cast<float>(font.left[g]) * scale,
            static_cast<float>(kAtlasCapTop) - static_cast<float>(font.cap_top) * scale,
            scale
        };
        for (int y = 0; y < kAtlasCell * s; ++y) {
            for (int x = 0; x < kAtlasCell * s; ++x) {
                // The point in the square's texels, a texel's centre at whole numbers.
                const float px = (static_cast<float>(x) + 0.5f) / s - 0.5f;
                const float py = (static_cast<float>(y) + 0.5f) / s - 0.5f;
                const float white = letter_cover(l, px, py, s);
                const float edge = letter_cover(l, px - 1.0f, py, s) * (1.0f - white);
                const float alpha = white + edge;
                std::uint8_t* o = out.pixels.data()
                                  + (static_cast<std::size_t>(at.row * kAtlasCell * s + y)
                                         * static_cast<std::size_t>(out.width)
                                     + static_cast<std::size_t>(at.col * kAtlasCell * s + x))
                                        * 4;
                const float shade = alpha > 0.0f ? (255.0f * white + 128.0f * edge) / alpha : 0.0f;
                o[0] = o[1] = o[2] = static_cast<std::uint8_t>(std::lround(shade));
                o[3] = static_cast<std::uint8_t>(std::lround(alpha * kOpaque));
            }
        }
    }
}

// The glyph atlas as a dump shows it: glyph_atlas() with the font's tab (`wide`) and narrow key
// (`narrow`) drawn in the keys' boxes, and the game's letters (`font`, none: the pixel letters) in
// their squares, so a pack maker sees the keys and can change them.
std::shared_ptr<const renderer::sharp_cells::Picture> shown_atlas(
    const Key& wide, const Key& narrow, const std::uint8_t* palette, const GameFont* font
) {
    auto out = std::make_shared<renderer::sharp_cells::Picture>(*glyph_atlas());
    // The game's letters in place of the pixel ones.
    if (font != nullptr) {
        draw_atlas_letters(*out, *font);
    }
    constexpr int s = kGlyphAtlasScale;
    // The tab's box first, then the narrow key's beside it.
    for (const bool is_narrow : {false, true}) {
        const Key& key = is_narrow ? narrow : wide;
        Picture blank{};
        blank.x1 = is_narrow ? kNarrowX1 : kFaceX1;
        const std::vector<std::uint8_t> sharp = sharp_picture(blank, key, palette);
        const int left = (is_narrow ? kCellW : 0) * s, top = kAtlasKeysY * s;
        for (int y = 0; y < kCellH * s; ++y) {
            for (int x = 0; x < kCellW * s; ++x) {
                // The sharp picture's pixel under this one's centre, and the texel's opacity.
                const int sx = (2 * x + 1) * kSharp / (2 * s), sy = (2 * y + 1) * kSharp / (2 * s);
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
                o[3] = palette[csm1(texel) * 4u + 3u];
            }
        }
    }
    return out;
}

}  // namespace

std::shared_ptr<const renderer::sharp_cells::Picture> glyph_atlas() {
    static const std::shared_ptr<const renderer::sharp_cells::Picture> atlas = [] {
        // 0 clear, 1 white, 2 the grey edge, as on the keys.
        std::array<std::array<std::uint8_t, kAtlasWidth>, kAtlasHeight> grid{};
        const auto draw = [&](AtlasCell at, int w, int h, auto each) {
            const int left = at.col * kAtlasCell + (kAtlasCell - (w + 1)) / 2;
            const int top = at.row * kAtlasCell + (kAtlasCell - h) / 2;
            each([&](int x, int y) {
                grid[static_cast<std::size_t>(top + y)][static_cast<std::size_t>(left + x)] = 1;
            });
        };
        for (std::size_t row = 0; row < kAtlasText.size(); ++row) {
            for (std::size_t col = 0; col < kAtlasText[row].size(); ++col) {
                const std::uint8_t* rows = glyph(kAtlasText[row][col], true);
                draw({static_cast<int>(col), static_cast<int>(row)}, 5, 7, [&](auto plot) {
                    each_bit(rows, 5, 7, Turn::Up, plot);
                });
            }
        }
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
        for (int lit = 0; lit <= static_cast<int>(MouseLit::Side); ++lit) {
            draw({lit, kAtlasMouseRow}, 9, 10, [&](auto plot) {
                each_mouse_bit(static_cast<MouseLit>(lit), plot);
            });
        }
        // The grey edge to the right of the strokes, as on the keys.
        for (auto& row : grid) {
            for (std::size_t x = row.size() - 1; x > 0; --x) {
                if (row[x] == 0 && row[x - 1] == 1) {
                    row[x] = 2;
                }
            }
        }
        // The keys' own pictures stay clear: a pack that leaves them so keeps the game's tab.
        auto out = std::make_shared<renderer::sharp_cells::Picture>();
        out->width = kAtlasWidth * kGlyphAtlasScale;
        out->height = kAtlasHeight * kGlyphAtlasScale;
        out->pixels.resize(static_cast<std::size_t>(out->width * out->height) * 4);
        for (int y = 0; y < out->height; ++y) {
            for (int x = 0; x < out->width; ++x) {
                const std::uint8_t v = grid[static_cast<std::size_t>(y / kGlyphAtlasScale)]
                                           [static_cast<std::size_t>(x / kGlyphAtlasScale)];
                if (v != 0) {
                    const std::uint8_t shade = v == 1 ? 255 : 128;
                    std::uint8_t* o =
                        out->pixels.data() + static_cast<std::size_t>(y * out->width + x) * 4;
                    o[0] = o[1] = o[2] = shade;
                    o[3] = kOpaque;  // as a dumped font is
                }
            }
        }
        return std::shared_ptr<const renderer::sharp_cells::Picture>(std::move(out));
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
    if (memory == nullptr || bank_word + 4 > ram || table + 16u * (kFontsMax + 1) > ram) {
        return false;
    }
    std::uint32_t bank = 0;
    std::memcpy(&bank, memory + bank_word, 4);
    if (bank == 0 || bank >= ram) {
        return false;
    }
    std::uint32_t palette = 0;
    for (int f = 0; f < kFontsMax; ++f) {
        const std::uint32_t record = table + 16u * static_cast<std::uint32_t>(f + 1);
        std::uint16_t texels16 = 0, clut16 = 0;
        std::memcpy(&texels16, memory + record + 8u, 2);
        std::memcpy(&clut16, memory + record + 0xAu, 2);
        // The third font is not loaded on the title's menus: its record is zero there.
        if (texels16 == 0 && clut16 == 0 && f >= 2) {
            break;
        }
        const std::uint32_t texels = bank + texels16 * 16u, clut = bank + clut16 * 16u;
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
    std::uint32_t h = 2166136261u;
    for (int i = 0; i < f.count; ++i) {
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            const std::uint8_t* row = row_of(f.font[static_cast<std::size_t>(i)], y);
            for (std::uint32_t u = 0; u < kFontWidth; ++u) {
                h = (h ^ row[u]) * 16777619u;
            }
        }
    }
    return h;
}

bool paint(const Fonts& f, const Labels& labels) {
    if (f.count < 1 || f.palette == nullptr) {
        return false;
    }
    std::array<Key, kFontsMax> keys{};
    for (int i = 0; i < f.count; ++i) {
        if (!blank_key(
                f.font[static_cast<std::size_t>(i)], f.palette, keys[static_cast<std::size_t>(i)]
            )) {
            return false;
        }
    }
    // The keys' letters, from the game's flattest font when it has the game's layout.
    const std::optional<GameFont> font = game_font(f);
    const GameFont* letters = font ? &*font : nullptr;
    // The first font's keys, drawn in the atlas a dump shows (the narrow one as Cross has it).
    const auto shown = shown_atlas(
        keys[0], narrow_key(keys[0], row_of(f.font[0], 0) + kCellU[Cross]), f.palette, letters
    );
    // Each font's new rows of cells, and the renderer's sharp pictures of them.
    std::array<std::vector<std::uint8_t>, kFontsMax> rows;
    std::vector<renderer::sharp_cells::Page> pages(static_cast<std::size_t>(f.count));
    for (int i = 0; i < f.count; ++i) {
        const std::uint8_t* from = row_of(f.font[static_cast<std::size_t>(i)], 0);
        rows[static_cast<std::size_t>(i)].assign(from, from + kFontWidth * kCellH);
        pages[static_cast<std::size_t>(i)] =
            {static_cast<int>(kFontWidth),
             static_cast<int>(kFontBytes / kFontWidth),
             kSharp,
             {},
             glyph_atlas(),
             shown};
    }
    for (int c = 0; c < kCells; ++c) {
        const std::string& label = labels[static_cast<std::size_t>(c)];
        if (label.empty()) {
            continue;
        }
        // The game's round buttons and sticks are narrower than its shoulder tabs, and its text
        // follows them closer: a narrow key there.
        const bool narrow = c < L1 || c > R2;
        const Picture p = key_picture(label, narrow, letters);
        const std::uint32_t u = kCellU[static_cast<std::size_t>(c)];
        for (int i = 0; i < f.count; ++i) {
            const Key key = narrow ? narrow_key(
                                         keys[static_cast<std::size_t>(i)],
                                         rows[static_cast<std::size_t>(i)].data() + u
                                     )
                                   : keys[static_cast<std::size_t>(i)];
            renderer::sharp_cells::Cell cell{
                static_cast<int>(u), static_cast<int>(kRow), kCellW, kCellH, {}, {}, {}, {}, {}
            };
            cell.rgb.reserve(static_cast<std::size_t>(kCellW * kCellH * 3));
            cell.game.reserve(static_cast<std::size_t>(kCellW * kCellH * 4));
            for (int y = 0; y < kCellH; ++y) {
                std::uint8_t* row = rows[static_cast<std::size_t>(i)].data()
                                    + static_cast<std::size_t>(y) * kFontWidth + u;
                for (int x = 0; x < kCellW; ++x) {
                    // The game's own texel, as the GS shows it (a pack's font is found by these).
                    const std::uint8_t* own = f.palette + csm1(row[x]) * 4u;
                    cell.game.insert(cell.game.end(), own, own + 4);
                    const std::uint8_t v =
                        p[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
                    row[x] =
                        v == 1 ? key.white
                        : v == 2
                            ? key.edge
                            : key.cell[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)];
                    const std::uint8_t* e = f.palette + csm1(row[x]) * 4u;
                    cell.rgb.insert(cell.rgb.end(), e, e + 3);
                }
            }
            cell.sharp = sharp_picture(p, key, f.palette);
            // The key without its glyphs, for a texture pack's glyph atlas to draw them on.
            Picture blank{};
            blank.x1 = p.x1;
            cell.blank = sharp_picture(blank, key, f.palette);
            cell.glyphs = p.glyphs;
            pages[static_cast<std::size_t>(i)].cells.push_back(std::move(cell));
        }
    }
    // The renderer knows the painted fonts before they are in memory, so it never draws them soft.
    renderer::sharp_cells::set(std::move(pages));
    for (int i = 0; i < f.count; ++i) {
        std::memcpy(
            row_of(f.font[static_cast<std::size_t>(i)], 0),
            rows[static_cast<std::size_t>(i)].data(),
            kFontWidth * kCellH
        );
    }
    return true;
}

void Painter::restore(const Fonts& f) {
    for (int i = 0; i < std::min(f.count, m_count); ++i) {
        const std::vector<std::uint8_t>& kept = m_cells[static_cast<std::size_t>(i)];
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            std::memcpy(
                row_of(f.font[static_cast<std::size_t>(i)], y),
                kept.data() + y * kFontWidth,
                kFontWidth
            );
        }
    }
    m_painted = false;
    renderer::sharp_cells::set({});
}

void Painter::update(const Fonts& f, const Labels& labels) {
    if (f.count < 1) {
        return;
    }
    const bool want =
        std::any_of(labels.begin(), labels.end(), [](const std::string& l) { return !l.empty(); });
    // The game (a level loaded) or another mod changed them since: they are not ours to put back.
    if (m_painted && (hash(f) != m_hash || f.count != m_count)) {
        m_painted = false;
    }
    if (!want) {
        if (m_painted) {
            restore(f);
        }
        return;
    }
    if (m_painted && labels == m_labels) {
        return;
    }
    if (m_painted) {
        restore(f);
    }
    m_count = f.count;
    for (int i = 0; i < f.count; ++i) {
        std::vector<std::uint8_t>& kept = m_cells[static_cast<std::size_t>(i)];
        kept.resize(static_cast<std::size_t>(kFontWidth) * kCellH);
        for (std::uint32_t y = 0; y < kCellH; ++y) {
            std::memcpy(
                kept.data() + y * kFontWidth,
                row_of(f.font[static_cast<std::size_t>(i)], y),
                kFontWidth
            );
        }
    }
    if (paint(f, labels)) {
        m_painted = true;
        m_hash = hash(f);
        m_labels = labels;
    }
}

}  // namespace openrac::key_prompts
