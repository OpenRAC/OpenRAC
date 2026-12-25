// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Up Your Arsenal's key icons (game/rac3/keyboard_mouse/key_icons.hpp) on two made-up fonts laid out
// as the game's: 4-bit letters and shoulder tabs, 8-bit round buttons and sticks, and a glyph
// table. The shoulder keys go over the tabs, the rest into clear space with their glyphs pointed
// there, or over the game's own icons when there is none; a texture pack finds the game's own image
// under the painted one; the gamepad puts every byte back.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "check.h"
#include "game/common/key_prompts.h"
#include "game/rac3/keyboard_mouse/key_icons.hpp"
#include "openrac/mod.hpp"
#include "polaris/assets/textures/sharp_cells.h"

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
// Image 1's rows down to its lowest icon: the disc's fonts keep few more.
constexpr std::uint32_t kIconRows = 51;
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

            // The disc's border has texels of the face's entry at two corners.
            if ((x == 27 && y == 1) || (x == 4 && y == 15)) {
                e = kFace;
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

            // The disc's palettes of the tabs are the same colours, some a step apart.
            if ((k >= 6 && k <= 8 && i == kEdge) || (k == 7 && i == kWhite)) {
                e[0] = e[1] = e[2] = static_cast<std::uint8_t>(e[0] - 1);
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
        // Image 1 is drawn with 256 colours, the other with 16.
        m[h + 0x30u + p] = image1 ? 0x13 : kbm3::kFourBits;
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

    // Image 1's rows with icons in them: some picture, in the palettes' entries.
    for (std::uint32_t t = 0; t < 64u * kIconRows; ++t) {
        m[h + kImage1 + t] = static_cast<std::uint8_t>(t % 7u);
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

// Image 1 of font 0 as the 2D layer decodes it with palette `k`: RGBA, 64 x 64.
std::vector<std::uint8_t> decoded_icons(const std::vector<std::uint8_t>& m, int k) {
    const std::uint32_t h = kHeaders[0];
    const std::uint8_t* p = m.data() + h + kPalettes + static_cast<std::uint32_t>(k) * 0x400u;
    std::vector<std::uint8_t> out;

    // Each texel, its entry's place in the palette's CSM1 order (bits 3 and 4 swapped).
    for (std::size_t t = 0; t < 64u * 64u; ++t) {
        const std::uint8_t v = m[h + kImage1 + t];
        const auto e = static_cast<std::size_t>((v & 0xE7) | ((v & 8) << 1) | ((v & 16) >> 1));

        out.insert(out.end(), p + e * 4, p + e * 4 + 4);
    }

    return out;
}

// Fills font `h`'s clear rows between the letters and the tabs with ink.
void ink_rows(std::vector<std::uint8_t>& m, std::uint32_t h) {
    std::memset(m.data() + h + kImage0 + 128u * 32u, 0x33, 128u * 58u);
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

// A key's letters come from the game's letters image: a pack's edit of it is on the key, and the
// dump's atlas holds the port's own glyphs alone.
void a_pack_edits_the_letters() {
    std::vector<std::uint8_t> m = memory();
    kbm3::KeyIcons icons;
    kp::Labels labels;

    labels[kp::L1] = "KeyE";
    icons.update(openrac::Memory(m.data()), kTable, labels);
    std::vector<std::uint8_t> game;
    std::vector<sc::Found> cells;
    const std::vector<std::uint8_t> painted = decoded(m, 0, 5);

    CHECK(sc::unpainted(256, 128, painted.data(), game, cells));
    const auto found = std::find_if(cells.begin(), cells.end(), [](const sc::Found& c) {
        return c.glyphs.size() == 2;
    });

    CHECK(found != cells.end());
    const sc::Found& key = *found;

    // The letters' image is the narrower font's, in the letters' own palette, as the game has it.
    CHECK(key.font != nullptr && key.font->rgba == decoded(memory(), 1, 0));
    CHECK(key.glyphs[1].font == 4 && key.glyphs[1].aw == 0);
    // The atlas: a texel a font texel, a whole cell a square, and a sign this font's keys take from
    // the port.
    CHECK(key.shown != nullptr && key.shown->width == 224 && key.shown->height == 64);
    CHECK(key.shown->pixels[(static_cast<std::size_t>(7 * 224) + 4) * 4 + 3] == 0x80);

    const auto drawn = [&](const sc::PackPictures& pack) {
        std::vector<std::uint8_t> cell(key.blank.size() / 3 * 4, 0x80);

        // The blank key's colours.
        for (std::size_t i = 0; i < key.blank.size() / 3; ++i) {
            std::copy_n(&key.blank[i * 3], 3, &cell[i * 4]);
        }

        sc::draw_glyphs(key, pack, key.w * key.scale, key.h * key.scale, cell.data());
        return cell;
    };
    // The pack's edit: E's cell filled, the rest of the image clear.
    sc::Picture font{256, 128, std::vector<std::uint8_t>(key.font->rgba.size(), 0)};
    const sc::FontGlyph& e = key.font->glyphs[4];

    CHECK(e.fx == 64 && e.fy == 0 && e.fw == 10 && e.fh == 11);

    // Each texel of E's cell.
    for (int i = 0; i < e.fw * e.fh; ++i) {
        const int at = (e.fy + i / e.fw) * 256 + e.fx + i % e.fw;

        std::fill_n(&font.pixels[static_cast<std::size_t>(at) * 4], 4, std::uint8_t{0x80});
    }

    const std::vector<std::uint8_t> before = drawn({});
    const std::vector<std::uint8_t> after = drawn({.font = &font});

    // The key's middle is inside the L the made-up E is, and clear there: the edit fills it.
    const std::size_t middle =
        static_cast<std::size_t>((key.h / 2 * key.w * key.scale + key.w / 2) * key.scale) * 4;

    CHECK(before[middle] < 0x40 && after[middle] >= 0x78);
    icons.update(openrac::Memory(m.data()), kTable, {});
    CHECK(m == memory());
}

// Where the letters of `key` start and end, across and down, in its sharp picture's pixels: where
// it is not as the picture without them, but for their grey edge.
struct InkBox {
    int left = 1 << 20, right = 0, top = 1 << 20, bottom = 0;
};

// Returns the box of the white texels of `key`.
InkBox ink_box(const sc::Found& key) {
    const int w = key.w * key.scale;
    InkBox out;

    // Each pixel of the sharp picture.
    for (int i = 0; i < w * key.h * key.scale; ++i) {
        // Over half of the letters' white (0x80), which nothing else on the key comes near.
        if (key.sharp[static_cast<std::size_t>(i) * 3] > 0x60) {
            out.left = std::min(out.left, i % w);
            out.right = std::max(out.right, i % w + 1);
            out.top = std::min(out.top, i / w);
            out.bottom = std::max(out.bottom, i / w + 1);
        }
    }

    return out;
}

// A key keeps the tab's border, and a sign that has no line of its own is on the key's middle.
void border_and_middle() {
    // A dash and a space bar, whose ink is not on its cell's middle, and the arrow of Enter.
    for (const char* label : {"Minus", "Space", "Enter"}) {
        std::vector<std::uint8_t> m = memory();
        kbm3::KeyIcons icons;
        kp::Labels labels;

        labels[kp::kCross] = label;
        icons.update(openrac::Memory(m.data()), kTable, labels);
        std::vector<std::uint8_t> game;
        std::vector<sc::Found> cells;
        const std::vector<std::uint8_t> painted = decoded(m, 0, 5);

        CHECK(sc::unpainted(256, 128, painted.data(), game, cells));
        const auto key = std::find_if(cells.begin(), cells.end(), [](const sc::Found& c) {
            return !c.sharp.empty();
        });

        CHECK(key != cells.end());

        // The rest needs the key.
        if (key == cells.end()) {
            return;
        }

        const int w = key->w * key->scale;
        const int h = key->h * key->scale;
        const InkBox ink = ink_box(*key);

        // The same margins each side, to the sharp pixel the glyphs start on.
        CHECK(std::abs(ink.left - (w - ink.right)) <= 1);
        CHECK(std::abs(ink.top - (h - ink.bottom)) <= 1);

        // The left end of the middle row is the border's grey, the middle is the face's.
        const auto grey = [&](int x) {
            return key->blank[static_cast<std::size_t>(h / 2 * w + x) * 3];
        };

        CHECK(grey(0) == 0x10 + kBorder * 8 && grey(w / 2) == 0x10 + kFace * 8);
    }
}

// With clear space for the round buttons only, as in the disc's first font, the sticks' keys go over
// the game's sticks: their glyphs stay, and the renderer has their sharp pictures.
void sticks_over_their_own() {
    std::vector<std::uint8_t> m = memory();

    // Only the tabs' rows are clear, right of the blank key.
    for (const std::uint32_t h : kHeaders) {
        ink_rows(m, h);
    }

    const std::vector<std::uint8_t> before = m;
    const openrac::Memory was(const_cast<std::uint8_t*>(before.data()));
    const openrac::Memory mem(m.data());
    const kbm3::Font f{kHeaders[0], kGlyphs[0], 0xBE};
    kbm3::KeyIcons icons;

    icons.update(mem, kTable, all_keys());

    // Each icon of the first font: only the round buttons moved.
    for (std::size_t c = 0; c < kbm3::kIconGlyphs.size(); ++c) {
        const kbm3::GlyphEntry a = kbm3::glyph_of(was, f, kbm3::kIconGlyphs[c]);
        const kbm3::GlyphEntry b = kbm3::glyph_of(mem, f, kbm3::kIconGlyphs[c]);
        const bool round = c <= kp::kCircle;

        CHECK((b.w0 != a.w0 || b.w4 != a.w4) == round);
    }

    // Each stick's palette draws its key sharp, and a pack finds the game's icons under it.
    for (const int k : {9, 10}) {
        const std::vector<std::uint8_t> painted = decoded_icons(m, k);
        std::vector<std::uint8_t> game;
        std::vector<sc::Found> cells;
        sc::Picture big;

        CHECK(painted != decoded_icons(before, k));
        CHECK(sc::picture(64, 64, painted.data(), big));
        CHECK(sc::unpainted(64, 64, painted.data(), game, cells));
        CHECK(game == decoded_icons(before, k));
        CHECK(std::any_of(cells.begin(), cells.end(), [](const sc::Found& found) {
            return !found.sharp.empty();
        }));
    }

    // What is in memory past the icons is not the image's: a change there is no change of the icons,
    // and stays when they go back.
    std::vector<std::uint8_t> after = before;

    // Both as the game has it now and as it should be then.
    for (std::vector<std::uint8_t>* to : {&m, &after}) {
        std::memset(to->data() + kHeaders[0] + kImage1 + 64u * kIconRows, 0x5A, 64u);
    }

    const std::vector<std::uint8_t> painted_once = m;

    icons.update(mem, kTable, all_keys());
    CHECK(m == painted_once);
    icons.update(mem, kTable, {});
    CHECK(m == after);
}

// With no clear space and no icons of 256 colours to paint over, nothing is painted.
void no_room() {
    std::vector<std::uint8_t> m = memory();

    // Every font's clear rows full of ink, the tabs' rows right of the tabs, and image 1's palettes
    // of another kind.
    for (const std::uint32_t h : kHeaders) {
        ink_rows(m, h);

        // Rows 90 to 107 right of the blank key.
        for (std::uint32_t y = 90; y < 108; ++y) {
            std::memset(m.data() + h + kImage0 + 128u * y + 84u, 0x33, 44u);
        }

        std::memset(m.data() + h + 0x30u, kbm3::kFourBits, 12);
    }

    const std::vector<std::uint8_t> before = m;
    kbm3::KeyIcons icons;

    icons.update(openrac::Memory(m.data()), kTable, all_keys());
    CHECK(m == before);
}

// A try before the fonts are loaded does not count: they are painted once they are there.
void fonts_loaded_late() {
    std::vector<std::uint8_t> m(kMemory);
    const openrac::Memory mem(m.data());
    kbm3::KeyIcons icons;

    const std::vector<std::uint8_t> before = memory();

    icons.update(mem, kTable, all_keys());
    std::copy(before.begin(), before.end(), m.begin());
    icons.update(mem, kTable, all_keys());
    CHECK(m != before);
}

// The game put something else where the painted fonts were: none of it is written over.
void memory_used_again() {
    std::vector<std::uint8_t> m = memory();
    const openrac::Memory mem(m.data());
    kbm3::KeyIcons icons;

    icons.update(mem, kTable, all_keys());
    std::fill(m.begin(), m.end(), std::uint8_t{0xA5});
    put<std::uint32_t>(m, kTable, 0);
    const std::vector<std::uint8_t> before = m;

    icons.update(mem, kTable, all_keys());
    CHECK(m == before);
    icons.update(mem, kTable, {});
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
    a_pack_edits_the_letters();
    border_and_middle();
    sticks_over_their_own();
    no_room();
    fonts_loaded_late();
    memory_used_again();
    no_fonts();
    std::puts("key icons rac3: done");

    return openrac::test::result();
}
