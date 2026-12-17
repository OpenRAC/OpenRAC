// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's key icons (game/rac3/keyboard_mouse/key_icons.hpp) on two made-up fonts laid out
// as the game's: 4-bit letters and shoulder tabs, 8-bit round buttons and sticks, and a glyph
// table. The shoulder keys go over the tabs, the rest into clear space with their glyphs pointed
// there; a texture pack finds the game's own image under the painted one; the gamepad puts every
// byte back.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "check.h"
#include "game/common/key_prompts.h"
#include "game/rac3/keyboard_mouse/key_icons.hpp"
#include "openrac/mod.hpp"
#include "renderer/textures/sharp_cells.h"

namespace {

namespace kp = openrac::key_prompts;
namespace sc = openrac::renderer::sharp_cells;

// The made-up memory: 2 MiB, the font table and the two fonts' headers and glyph tables.
constexpr std::uint32_t kMemory = 0x00200000u;
constexpr std::uint32_t kTable = 0x001D55D0u;
constexpr std::array<std::uint32_t, 2> kHeaders = {0x00100000u, 0x00120000u};
constexpr std::array<std::uint32_t, 2> kGlyphs = {0x00110000u, 0x00130000u};
// Each font's images and palettes, from its header: image 0 (4-bit, 256 x 128, 108 rows kept),
// image 1 (8-bit, 64 x 64), then twelve palettes of 1 KiB.
constexpr std::uint32_t kImage0 = 0x200u;
constexpr std::uint32_t kImage0Bytes = 0x3600u;
constexpr std::uint32_t kImage1 = kImage0 + kImage0Bytes;
constexpr std::uint32_t kPalettes = kImage1 + 0x1000u;
constexpr int kPaletteCount = 12;
// The tabs' row and the columns of L1, R1, L2, R2 and the blank key, as font 0 has them.
constexpr int kTabV = 90;
constexpr std::array<int, 5> kTabU = {1, 34, 67, 100, 133};
// The tabs' entries: clear, the letters' edge, the face, the border, and the letters' white.
constexpr std::uint8_t kClear = 0, kEdge = 1, kFace = 2, kBorder = 6, kWhite = 9;

// Writes `v` at `a` of `m`.
template <class T>
void put(std::vector<std::uint8_t>& m, std::uint32_t a, T v) {
    std::memcpy(m.data() + a, &v, sizeof v);
}

// Sets texel `x`, `y` of the 4-bit image at `image` to `e`.
void texel(std::vector<std::uint8_t>& m, std::uint32_t image, int x, int y, std::uint8_t e) {
    const auto at = static_cast<std::size_t>(y * 256 + x);
    std::uint8_t& pair = m[image + at / 2];

    pair = (at & 1u) != 0 ? static_cast<std::uint8_t>((pair & 0x0F) | (e << 4))
                          : static_cast<std::uint8_t>((pair & 0xF0) | e);
}

// Writes glyph `code` of the table at `glyphs`: its page, cell and how far down it is drawn.
void glyph(
    std::vector<std::uint8_t>& m,
    std::uint32_t glyphs,
    std::uint32_t code,
    int page,
    kp::Rect r,
    int down
) {
    put<std::uint32_t>(m, glyphs + code * 8u, static_cast<std::uint32_t>(page | (r.x << 16)));
    put<std::uint32_t>(
        m,
        glyphs + code * 8u + 4u,
        static_cast<std::uint32_t>(r.y | ((down & 0xFF) << 9) | (r.h << 17) | (r.w << 23))
    );
}

// Draws a shoulder tab at `u` of the tabs' row: clear columns round a 24-wide body, its border,
// its face, and (`letter`) a white stroke with its edge.
void draw_tab(std::vector<std::uint8_t>& m, std::uint32_t image, int u, bool letter) {
    // Each texel of the 32 x 16 cell.
    for (int y = 0; y < 16; ++y) {
        // Across the cell: the body is columns 4 to 27, its face 6 to 25 on rows 2 to 13.
        for (int x = 0; x < 32; ++x) {
            const bool body = x >= 4 && x < 28;
            const bool face = x >= 6 && x < 26 && y >= 2 && y < 14;
            std::uint8_t e = body ? (face ? kFace : kBorder) : kClear;

            // The letter: a stroke down column 12, its edge on column 13.
            if (letter && face && y >= 4 && y < 12 && (x == 12 || x == 13)) {
                e = x == 12 ? kWhite : kEdge;
            }

            texel(m, image, u + x, kTabV + y, e);
        }
    }
}

// Writes the palettes: 0 a grey ramp of opacity (the letters'), the tabs' (5 to 8 and 11), and
// the rest some colour.
void palettes(std::vector<std::uint8_t>& m, std::uint32_t header) {
    // Each palette, 16 entries of RGBA at the start of its 1 KiB.
    for (int k = 0; k < kPaletteCount; ++k) {
        const std::uint32_t p = header + kPalettes + static_cast<std::uint32_t>(k) * 0x400u;

        put<std::int32_t>(
            m,
            header + 0x90u + 4u * static_cast<std::uint32_t>(k),
            static_cast<std::int32_t>(kPalettes + static_cast<std::uint32_t>(k) * 0x400u)
        );

        // Each entry: the letters' ramp, or the tab's colours.
        for (std::uint32_t i = 0; i < 16; ++i) {
            const auto grey = static_cast<std::uint8_t>(0x10 + i * 8);
            std::array<std::uint8_t, 4> e = {grey, grey, grey, 0x80};

            // Palette 0: one grey, its opacity growing with the entry.
            if (k == 0) {
                e = {0x80, 0x80, 0x80, static_cast<std::uint8_t>(i * 0x08 + (i == 15 ? 7 : 0))};
            } else if (i == kClear) {
                e = {0, 0, 0, 0};
            } else if (i == kWhite) {
                e = {0x80, 0x80, 0x80, 0x80};
            }

            std::memcpy(m.data() + p + i * 4u, e.data(), 4);
        }
    }
}

// The font's pages: 0 the letters (image 0, palette 0), 1 to 4 the round buttons and 9, 10 the
// sticks (image 1), 5 to 8 the shoulder tabs and 11 the blank key (image 0).
void header(std::vector<std::uint8_t>& m, std::uint32_t h) {
    m[h] = kPaletteCount;
    m[h + 1] = 2;

    // Each page's image and palette.
    for (std::uint32_t p = 0; p < 12; ++p) {
        const bool image1 = (p >= 1 && p <= 4) || p == 9 || p == 10;

        m[h + 0x10u + 2u * p] = image1 ? 1 : 0;
        m[h + 0x11u + 2u * p] = static_cast<std::uint8_t>(p);
    }

    m[h + 0x40u] = kbm3::kFourBits;
    m[h + 0x41u] = 0x13;
    put<std::int16_t>(m, h + 0x50u, 8);
    put<std::int16_t>(m, h + 0x52u, 7);
    put<std::int16_t>(m, h + 0x54u, 6);
    put<std::int16_t>(m, h + 0x56u, 6);
    put<std::int32_t>(m, h + 0xD0u, static_cast<std::int32_t>(kImage0));
    put<std::int32_t>(m, h + 0xD4u, static_cast<std::int32_t>(kImage1));
    palettes(m, h);
}

// Draws the letters A-Z and 0-9 in the letters' page, 10 x 11 each in 16-texel steps on rows 0
// and 16, and writes their glyphs: an L of full opacity.
void letters(std::vector<std::uint8_t>& m, std::uint32_t h, std::uint32_t glyphs) {
    // Each letter and digit.
    for (int g = 0; g < 36; ++g) {
        const kp::Rect r{(g % 16) * 16, (g / 16) * 16, 10, 11};
        const auto code = static_cast<std::uint32_t>(g < 26 ? 'A' + g : '0' + g - 26);

        // The letter's ink: its left column and its foot.
        for (int y = 0; y < r.h; ++y) {
            // Across the letter.
            for (int x = 0; x < r.w; ++x) {
                // Ink on the left two columns and the foot's two rows.
                if (x < 2 || y >= r.h - 2) {
                    texel(m, h + kImage0, r.x + x, r.y + y, 15);
                }
            }
        }

        glyph(m, glyphs, code, 0, r, 8);
    }
}

// A made-up font `i`: its header, images, palettes and glyph table, as font 0 of the game.
void font(std::vector<std::uint8_t>& m, int i) {
    const std::uint32_t h = kHeaders[static_cast<std::size_t>(i)];
    const std::uint32_t g = kGlyphs[static_cast<std::size_t>(i)];

    header(m, h);
    letters(m, h, g);

    // The four shoulder tabs, then the blank key.
    for (std::size_t t = 0; t < kTabU.size(); ++t) {
        draw_tab(m, h + kImage0, kTabU[t], t < 4);
        glyph(
            m,
            g,
            t < 4 ? 0x14 + static_cast<std::uint32_t>(t) : 0x1A,
            t < 4 ? 5 + static_cast<int>(t) : 11,
            {kTabU[t], kTabV, 32, 16},
            2
        );
    }

    // The round buttons and the sticks, in image 1.
    glyph(m, g, 0x10, 1, {1, 18, 16, 16}, 2);
    glyph(m, g, 0x11, 2, {0, 1, 16, 16}, 2);
    glyph(m, g, 0x12, 3, {17, 1, 16, 16}, 2);
    glyph(m, g, 0x13, 4, {34, 1, 16, 16}, 2);
    glyph(m, g, 0x18, 9, {18, 18, 32, 16}, 2);
    glyph(m, g, 0x19, 10, {1, 35, 32, 16}, 2);
    put<std::int32_t>(m, g - 4u, 0xBE);
    put<std::uint32_t>(m, kTable + 4u * static_cast<std::uint32_t>(i), h);
    put<std::uint32_t>(m, kTable + 8u + 4u * static_cast<std::uint32_t>(i), g);
}

// The memory with both fonts.
std::vector<std::uint8_t> memory() {
    std::vector<std::uint8_t> m(kMemory);

    font(m, 0);
    font(m, 1);

    return m;
}

// Labels for every icon.
kp::Labels all_keys() {
    kp::Labels l;

    l[kp::kCross] = "Space";
    l[kp::kSquare] = "KeyE";
    l[kp::kTriangle] = "KeyQ";
    l[kp::kCircle] = "KeyC";
    l[kp::L1] = "MouseRight";
    l[kp::L2] = "KeyF";
    l[kp::R1] = "MouseLeft";
    l[kp::R2] = "KeyR";
    l[kp::kLeftStick] = "WASD";
    l[kp::kRightStick] = "Mouse";

    return l;
}

// Image 0 of font `i` as the 2D layer decodes it with palette `k`: RGBA, 256 x 128.
std::vector<std::uint8_t> decoded(const std::vector<std::uint8_t>& m, int i, int k) {
    const std::uint32_t h = kHeaders[static_cast<std::size_t>(i)];
    const std::uint8_t* p = m.data() + h + kPalettes + static_cast<std::uint32_t>(k) * 0x400u;
    std::vector<std::uint8_t> out;

    // Each texel, the low half of a byte first.
    for (std::size_t t = 0; t < 256u * 128u; ++t) {
        const std::uint8_t pair = m[h + kImage0 + t / 2];
        const auto e = static_cast<std::size_t>((t & 1u) != 0 ? pair >> 4 : pair & 0xF);

        out.insert(out.end(), p + e * 4, p + e * 4 + 4);
    }

    return out;
}

// The round buttons and sticks move into clear space, drawn from L1's page; the shoulder keys stay
// over their tabs; nothing else of the glyphs changes.
void glyphs_point_at_the_keys(
    const std::vector<std::uint8_t>& before, const std::vector<std::uint8_t>& m
) {
    const openrac::Memory was(const_cast<std::uint8_t*>(before.data()));
    const openrac::Memory now(const_cast<std::uint8_t*>(m.data()));
    const kbm3::Font f{kHeaders[0], kGlyphs[0], 0xBE};

    // Each icon of the first font.
    for (std::size_t c = 0; c < kbm3::kIconGlyphs.size(); ++c) {
        const kbm3::GlyphEntry a = kbm3::glyph_of(was, f, kbm3::kIconGlyphs[c]);
        const kbm3::GlyphEntry b = kbm3::glyph_of(now, f, kbm3::kIconGlyphs[c]);
        const bool shoulder = c >= kp::L1 && c <= kp::R2;

        CHECK(b.rect().w == a.rect().w && b.rect().h == a.rect().h && b.down() == a.down());
        CHECK(shoulder ? b.page() == a.page() : b.page() == 5);
        CHECK(shoulder == (b.rect().x == a.rect().x && b.rect().y == a.rect().y));
        // A moved key lies in the rows the font keeps, away from the tabs.
        CHECK(b.rect().y + 16 <= 108);
    }
}

// Paints all keys, checks the glyphs, the texture pack's view and the put back.
void paint_and_put_back() {
    std::vector<std::uint8_t> m = memory();
    const std::vector<std::uint8_t> before = m;
    const openrac::Memory mem(m.data());
    kbm3::KeyIcons icons;

    icons.update(mem, kTable, all_keys());
    CHECK(m != before);
    glyphs_point_at_the_keys(before, m);

    // A pack finds the game's image under each painted texture: the tabs' and the letters'.
    for (const int k : {0, 5, 6, 11}) {
        const std::vector<std::uint8_t> painted = decoded(m, 0, k);
        std::vector<std::uint8_t> game;
        std::vector<sc::Found> cells;

        CHECK(painted != decoded(before, 0, k));
        CHECK(sc::unpainted(256, 128, painted.data(), game, cells));
        CHECK(game == decoded(before, 0, k));
    }

    // The keys' own palette gives the sharp pictures.
    sc::Picture big;
    const std::vector<std::uint8_t> painted = decoded(m, 0, 5);

    CHECK(sc::picture(256, 128, painted.data(), big));
    CHECK(big.width == 256 * 6);

    // The same labels again change nothing.
    const std::vector<std::uint8_t> painted_once = m;

    icons.update(mem, kTable, all_keys());
    CHECK(m == painted_once);

    // The gamepad puts every byte back, and the renderer forgets the cells.
    icons.update(mem, kTable, {});
    CHECK(m == before);
    std::vector<std::uint8_t> game;
    std::vector<sc::Found> cells;
    const std::vector<std::uint8_t> plain = decoded(m, 0, 5);

    CHECK(!sc::unpainted(256, 128, plain.data(), game, cells));
}

// With no clear space for the round buttons, nothing is painted.
void no_room() {
    std::vector<std::uint8_t> m = memory();

    // Every font's clear rows full of ink, and the tabs' rows right of the tabs.
    for (const std::uint32_t h : kHeaders) {
        std::memset(m.data() + h + kImage0 + 128u * 32u, 0x33, 128u * 58u);

        // Rows 90 to 107 right of the blank key.
        for (std::uint32_t y = 90; y < 108; ++y) {
            std::memset(m.data() + h + kImage0 + 128u * y + 84u, 0x33, 44u);
        }
    }

    const std::vector<std::uint8_t> before = m;
    kbm3::KeyIcons icons;

    icons.update(openrac::Memory(m.data()), kTable, all_keys());
    CHECK(m == before);
}

// A font table that names no fonts leaves memory as it is.
void no_fonts() {
    std::vector<std::uint8_t> m(kMemory);
    kbm3::KeyIcons icons;

    icons.update(openrac::Memory(m.data()), kTable, all_keys());
    CHECK(m == std::vector<std::uint8_t>(kMemory));
}

}  // namespace

int main() {
    paint_and_put_back();
    no_room();
    no_fonts();
    std::puts("key icons rac3: done");

    return openrac::test::result();
}
