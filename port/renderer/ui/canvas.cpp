// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The canvas's code (canvas.h): its 5 by 7 font, with the punctuation the developer menu needs and
// the pad's face button symbols (the mods' button tokens, interface 1.31), the filled rectangles
// and the text.

#include "canvas.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>

namespace openrac::renderer::ui {

namespace {

// The bytes a pixel has.
constexpr std::size_t kBytesPerPixel = 4;
constexpr int kOpaque = 255;

// One 5 by 7 glyph: 7 rows of 5 columns, '#' lit.
struct Glyph {
    char c;
    const char* rows;
};

// The developer menu's font, with the punctuation a name, an address or a hint needs.
constexpr Glyph kFont[] = {
    {'A', " ### #   ##   #######   ##   ##   #"}, {'B', "#### #   ##   ##### #   ##   ##### "},
    {'C', " ### #   ##    #    #    #   # ### "}, {'D', "#### #   ##   ##   ##   ##   ##### "},
    {'E', "######    #    #### #    #    #####"}, {'F', "######    #    #### #    #    #    "},
    {'G', " ### #   ##    # ####   ##   # ####"}, {'H', "#   ##   ##   #######   ##   ##   #"},
    {'I', " ###   #    #    #    #    #   ### "}, {'J', "  ###   #    #    #    # #  #  ##  "},
    {'K', "#   ##  # # #  ##   # #  #  # #   #"}, {'L', "#    #    #    #    #    #    #####"},
    {'M', "#   ### ### # ##   ##   ##   ##   #"}, {'N', "#   ###  ## # ##  ###   ##   ##   #"},
    {'O', " ### #   ##   ##   ##   ##   # ### "}, {'P', "#### #   ##   ##### #    #    #    "},
    {'Q', " ### #   ##   ##   ## # ##  #  ## #"}, {'R', "#### #   ##   ##### # #  #  # #   #"},
    {'S', " #####    #     ###     #    ##### "}, {'T', "#####  #    #    #    #    #    #  "},
    {'U', "#   ##   ##   ##   ##   ##   # ### "}, {'V', "#   ##   ##   ##   ##   # # #   #  "},
    {'W', "#   ##   ##   ## # ## # ## # # # # "}, {'X', "#   ##   # # #   #   # # #   ##   #"},
    {'Y', "#   ##   # # #   #    #    #    #  "}, {'Z', "#####    #   #   #   #   #    #####"},
    {'0', " ### #   ##  ### # ###  ##   # ### "}, {'1', "  #   ##    #    #    #    #   ### "},
    {'2', " ### #   #    #   #   #   #   #####"}, {'3', "#####   #   #     #     ##   # ### "},
    {'4', "   #   ##  # # #  # #####   #    # "}, {'5', "######    ####     #    ##   # ### "},
    {'6', "  ##  #   #    #### #   ##   # ### "}, {'7', "#####    #   #   #   #    #    #   "},
    {'8', " ### #   ##   # ### #   ##   # ### "}, {'9', " ### #   ##   # ####    #   #  ##  "},
    {'(', "   #   #   #    #    #     #     # "}, {')', " #     #     #    #    #   #   #   "},
    {'-', "                ###                "}, {':', "      ##   ##        ##   ##       "},
    {'.', "                          ##   ##  "}, {'\'', "  #    #   #                       "},
    {'/', "    #    #   #   #   #   #    #    "}, {'>', " #     #     #     #   #   #   #   "},
    {',', "                     ##    #   #   "}, {'+', "       #    #  #####  #    #       "},
    {'_', "                              #####"}, {'!', "  #    #    #    #    #         #  "},
    {'?', " ### #   #    #   #   #         #  "}, {'<', "   #   #   #   #     #     #     # "},
    {'*', "     # # # ### ##### ### # # #     "}, {'#', " # # ##### # #  # # ##### # #      "},
    {'=', "          #####     #####          "}, {'[', " ###  #    #    #    #    #    ### "},
    {']', " ###    #    #    #    #    #  ### "}, {'"', " # #  # #                          "},
};

// The pad's face buttons, Cross, Circle, Triangle and Square: the characters of the mods' button
// tokens (OPENRAC_UI_CROSS ..., interface 1.31), which their overlays' text draws as these icons.
constexpr Glyph kPadFont[] = {
    {0x10, "     #   # # #   #   # # #   #     "},
    {0x11, "      ### #   ##   ##   # ###      "},
    {0x12, "       #   # #  # # #   ######     "},
    {0x13, "     ######   ##   ##   ######     "},
};

// Returns the byte `channel` (0 red, 1 green, 2 blue, 3 alpha) of a colour 0xRRGGBBAA.
std::uint8_t channel(std::uint32_t colour, int channel) {
    constexpr int kBitsPerChannel = 8;
    constexpr int kLastChannel = 3;

    return static_cast<std::uint8_t>(colour >> (kBitsPerChannel * (kLastChannel - channel)));
}

}  // namespace

const char* glyph_rows(char c) {
    const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    // Letters are looked up upper case, as the font has only capitals.
    for (const Glyph& g : kFont) {
        // A glyph whose rows were mistyped short is no glyph.
        if (g.c == upper
            && std::strlen(g.rows) >= static_cast<std::size_t>(kGlyphColumns) * kGlyphRows) {
            return g.rows;
        }
    }

    // The pad's button characters are matched exactly, as they are not letters.
    for (const Glyph& g : kPadFont) {
        // A button token draws as its icon.
        if (g.c == c) {
            return g.rows;
        }
    }

    return nullptr;
}

Canvas::Canvas(int width, int height, std::uint32_t colour)
    : m_width(std::max(0, width)),
      m_height(std::max(0, height)),
      m_rgba(
          static_cast<std::size_t>(m_width) * static_cast<std::size_t>(m_height) * kBytesPerPixel
      ) {
    clear(colour);
}

void Canvas::clear(std::uint32_t colour) {
    // Every pixel takes the colour, byte by byte.
    for (std::size_t at = 0; at < m_rgba.size(); at += kBytesPerPixel) {
        // One byte per channel, red to alpha.
        for (int c = 0; c < static_cast<int>(kBytesPerPixel); ++c) {
            m_rgba[at + static_cast<std::size_t>(c)] = channel(colour, c);
        }
    }
}

void Canvas::fill(int x, int y, int w, int h, std::uint32_t colour) {
    const int alpha = channel(colour, 3);

    // A colour with no alpha changes nothing.
    if (alpha == 0) {
        return;
    }

    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(m_width, x + std::max(0, w));
    const int y1 = std::min(m_height, y + std::max(0, h));

    // Only the part of the rectangle inside the canvas is drawn.
    for (int row = y0; row < y1; ++row) {
        // Each pixel of the row is blended with the colour.
        for (int col = x0; col < x1; ++col) {
            const std::size_t at =
                (static_cast<std::size_t>(row) * static_cast<std::size_t>(m_width)
                 + static_cast<std::size_t>(col))
                * kBytesPerPixel;

            // Red, green and blue are blended; the alpha byte is left as it was.
            for (int c = 0; c < 3; ++c) {
                // Over: the colour by its alpha, what was there by the rest.
                const int under = m_rgba[at + static_cast<std::size_t>(c)];
                const int over = channel(colour, c);

                m_rgba[at + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(
                    (over * alpha + under * (kOpaque - alpha) + kOpaque / 2) / kOpaque
                );
            }

            const int under_alpha = m_rgba[at + 3];

            m_rgba[at + 3] = static_cast<std::uint8_t>(
                alpha + (under_alpha * (kOpaque - alpha) + kOpaque / 2) / kOpaque
            );
        }
    }
}

namespace {

// The size and colour text is drawn in.
struct Ink {
    int scale = 1;             // Pixels a glyph pixel takes, across and down.
    std::uint32_t colour = 0;  // 0xRRGGBBAA.
};

// Draws one glyph's lit pixels from (x, y), its top left, each `ink.scale` pixels square.
void draw_glyph(Canvas& canvas, const char* rows, int x, int y, Ink ink) {
    const int scale = ink.scale;

    // Each row of the glyph, top to bottom.
    for (int r = 0; r < kGlyphRows; ++r) {
        // Each column of the row, left to right.
        for (int col = 0; col < kGlyphColumns; ++col) {
            // Only the glyph's lit pixels are drawn.
            if (rows[r * kGlyphColumns + col] == '#') {
                canvas.fill(x + col * scale, y + r * scale, scale, scale, ink.colour);
            }
        }
    }
}

}  // namespace

int Canvas::draw_text(int x, int y, std::string_view text, std::uint32_t colour, int size) {
    const int scale = std::clamp(size, 1, kMaxTextSize);
    int at_x = x;
    int at_y = y;

    // Each character takes one cell, left to right.
    for (const char c : text) {
        // A newline goes back to the first column, a line down.
        if (c == '\n') {
            at_x = x;
            at_y += kGlyphCellHeight * scale;
            continue;
        }

        // A character the font has is drawn pixel by lit pixel; any other leaves its cell blank.
        if (const char* rows = glyph_rows(c)) {
            draw_glyph(*this, rows, at_x, at_y, {scale, colour});
        }

        at_x += kGlyphCellWidth * scale;
    }

    return at_x;
}

std::uint32_t Canvas::pixel(int x, int y) const {
    // Outside the picture there is no pixel.
    if (x < 0 || y < 0 || x >= m_width || y >= m_height) {
        return 0;
    }

    const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(m_width)
                            + static_cast<std::size_t>(x))
                           * kBytesPerPixel;

    return rgba(m_rgba[at], m_rgba[at + 1], m_rgba[at + 2], m_rgba[at + 3]);
}

}  // namespace openrac::renderer::ui
