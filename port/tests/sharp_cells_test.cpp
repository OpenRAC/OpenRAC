// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's sharper cells (polaris/assets/textures/sharp_cells.h) of several owners: the built-ins'
// and each mod's pages kept apart, the matching pages of one scale drawn together, the first on
// top, and one owner's change leaving the others'.
// The textures and pictures are made up; each expected red is a grey or texel value set below.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/sharp_cells.h"

namespace sharp = openrac::renderer::sharp_cells;

namespace {

// The test texture's size in texels.
constexpr int kWidth = 8;
constexpr int kHeight = 4;

// The test's texture as the renderer converts it: texel (x, y) is (10x, 10y, 7), opaque.
std::vector<std::uint8_t> texture() {
    std::vector<std::uint8_t> t(static_cast<std::size_t>(kWidth) * kHeight * 4);

    // Every row of the texture.
    for (int y = 0; y < kHeight; ++y) {
        // Every texel of the row.
        for (int x = 0; x < kWidth; ++x) {
            std::uint8_t* p = &t[(static_cast<std::size_t>(y) * kWidth + x) * 4];

            p[0] = static_cast<std::uint8_t>(x * 10);
            p[1] = static_cast<std::uint8_t>(y * 10);
            p[2] = 7;
            p[3] = 255;
        }
    }

    return t;
}

// A page of the test's texture with one cell at (x, y), 2 x 2 texels, in the texture's colours,
// its sharper picture all `grey`.
sharp::Page page(int x, int y, int scale, std::uint8_t grey) {
    sharp::Cell c{x, y, 2, 2, {}, {}, {}, {}, {}};
    const std::vector<std::uint8_t> t = texture();

    // The cell's two rows.
    for (int dy = 0; dy < 2; ++dy) {
        // The cell's two texels in the row.
        for (int dx = 0; dx < 2; ++dx) {
            const std::uint8_t* p = &t[(static_cast<std::size_t>(y + dy) * kWidth + x + dx) * 4];

            c.rgb.insert(c.rgb.end(), p, p + 3);
        }
    }

    c.sharp.assign(std::size_t{2} * scale * 2 * scale * 3, grey);

    return {kWidth, kHeight, scale, {c}, nullptr, nullptr, nullptr};
}

// The red of the picture's pixel at (x, y).
int red(const sharp::Picture& p, int x, int y) {
    return p.pixels[(static_cast<std::size_t>(y) * p.width + x) * 4];
}

// Checks that the built-ins' and each mod's pages are kept apart, and one owner's change leaves the
// others'.
void test_owners_are_kept_apart() {
    const std::vector<std::uint8_t> t = texture();
    int first = 0;
    int second = 0;
    const sharp::Owner mod = &first;
    const sharp::Owner other = &second;
    sharp::Picture big;

    CHECK(!sharp::picture(kWidth, kHeight, t.data(), big));

    // The built-ins' page alone: its cell sharp, the rest scaled up (texel 4's red is 40).
    sharp::set({page(0, 0, 2, 200)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(big.width == kWidth * 2 && big.height == kHeight * 2);
    CHECK(red(big, 0, 0) == 200 && red(big, 3, 3) == 200);
    CHECK(red(big, 9, 1) < 60);

    // A mod's page of the same texture: both owners' cells, and the built-ins' stay.
    sharp::set(mod, {page(4, 0, 2, 100)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(red(big, 0, 0) == 200 && red(big, 9, 1) == 100);

    // The built-ins clear theirs (the key prompts back on the pad): the mod's stays.
    sharp::set({});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(red(big, 0, 0) == 0 && red(big, 9, 1) == 100);

    // Another mod's page of another scale: the first matching page's scale is drawn, so it waits.
    sharp::set(other, {page(4, 2, 3, 50)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(big.width == kWidth * 2 && red(big, 9, 5) != 50);
    // The mod clears its own (its unload): the other's is drawn, at its scale.
    sharp::set(mod, {});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(big.width == kWidth * 3 && red(big, 12, 6) == 50 && red(big, 0, 0) == 0);
    sharp::set(other, {});
    CHECK(!sharp::picture(kWidth, kHeight, t.data(), big));
}

// Checks that the first owner to set its pages is on top, and a changed texel drops only its page.
void test_the_first_is_drawn_on_top() {
    const std::vector<std::uint8_t> t = texture();
    int first = 0;
    int second = 0;
    const sharp::Owner mod = &first;
    const sharp::Owner other = &second;
    sharp::Picture big;

    // Two mods on one cell: the one that set pages first is on top, and setting them again keeps
    // its place.
    sharp::set(other, {page(2, 2, 2, 60)});
    sharp::set(mod, {page(2, 2, 2, 90)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(red(big, 4, 4) == 60);
    sharp::set(other, {page(2, 2, 2, 70)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(red(big, 4, 4) == 70);

    // The built-ins come first whenever they set theirs.
    sharp::set({page(2, 2, 2, 210)});
    CHECK(sharp::picture(kWidth, kHeight, t.data(), big));
    CHECK(red(big, 4, 4) == 210);

    // A texel of a cell not as given (another owner painted over it since): that page is not
    // drawn (nor the mods', whose cell has the texel too), the others are.
    std::vector<std::uint8_t> changed = t;

    changed[(std::size_t{2} * kWidth + 3) * 4] ^= 1;
    sharp::set({page(2, 0, 2, 210), page(3, 2, 2, 230)});
    CHECK(sharp::picture(kWidth, kHeight, changed.data(), big));
    CHECK(red(big, 4, 0) == 210 && red(big, 6, 4) != 230 && red(big, 4, 4) != 70);
    // None matches: drawn as before.
    sharp::set({page(3, 2, 2, 230)});
    CHECK(!sharp::picture(kWidth, kHeight, changed.data(), big));

    sharp::set({});
    sharp::set(mod, {});
    sharp::set(other, {});
    CHECK(!sharp::picture(kWidth, kHeight, t.data(), big));
}

// A page that knows the game's texels under its cell: the texture as the game made it, with the
// cell found; a page that does not know them is left out.
void test_the_game_texels_come_back() {
    const std::vector<std::uint8_t> t = texture();
    std::vector<std::uint8_t> game;
    std::vector<sharp::Found> cells;

    sharp::set({page(2, 0, 2, 90)});
    CHECK(!sharp::unpainted(kWidth, kHeight, t.data(), game, cells) && cells.empty());

    sharp::Page known = page(2, 0, 2, 90);

    known.cells[0].game.assign(std::size_t{2} * 2 * 4, 200);
    sharp::set({known, page(4, 2, 2, 50)});
    CHECK(sharp::unpainted(kWidth, kHeight, t.data(), game, cells));
    CHECK(game.size() == t.size() && cells.size() == 1);
    CHECK(
        cells.size() == 1 && cells[0].x == 2 && cells[0].y == 0 && cells[0].w == 2
        && cells[0].scale == 2 && cells[0].sharp.size() == std::size_t{4} * 4 * 3
    );
    // The cell's texels are the game's, the rest the texture's.
    const auto texel = [&](int x, int y) {
        return game[(static_cast<std::size_t>(y) * kWidth + x) * 4];
    };
    CHECK(texel(2, 0) == 200 && texel(3, 1) == 200 && texel(4, 0) == 40 && texel(1, 1) == 10);
    // Painted over since: not found.
    std::vector<std::uint8_t> changed = t;

    changed[(std::size_t{0} * kWidth + 2) * 4] ^= 1;
    CHECK(!sharp::unpainted(kWidth, kHeight, changed.data(), game, cells));
    sharp::set({});
}

// Returns a `side` x `side` cell, grey and half opaque everywhere.
std::vector<std::uint8_t> grey_cell(int side) {
    std::vector<std::uint8_t> cell(static_cast<std::size_t>(side) * side * 4, 0);

    // Each pixel's three colour bytes and its alpha.
    for (std::size_t i = 0; i < cell.size(); i += 4) {
        cell[i] = cell[i + 1] = cell[i + 2] = 60;
        cell[i + 3] = 0x80;
    }

    return cell;
}

// Returns a pack's 8 x 4 picture of the glyph atlas, its top left 4 x 4 the red square.
std::vector<std::uint8_t> packed_red_square() {
    std::vector<std::uint8_t> packed(std::size_t{8} * 4 * 4, 0);

    // The pack's picture's top left 4 x 4 is the red square, twice its 2 x 2 size.
    for (int y = 0; y < 4; ++y) {
        // Each texel of the row.
        for (int x = 0; x < 4; ++x) {
            std::uint8_t* t = &packed[(static_cast<std::size_t>(y) * 8 + x) * 4];

            t[0] = 250;
            t[3] = 0x80;
        }
    }

    return packed;
}

// Glyphs from an atlas: a picture of it at another size gives the same parts; a part is drawn
// over the cell where its glyph says, only from its own texels, and a clear part leaves it be.
void test_glyphs_from_an_atlas() {
    // The atlas, 4 x 2: a red square and a clear one, 2 x 2 each.
    auto atlas = std::make_shared<sharp::Picture>();

    atlas->width = 4;
    atlas->height = 2;
    atlas->pixels.assign(std::size_t{4} * 2 * 4, 0);
    // A pack's picture of it, twice as big.
    const std::vector<std::uint8_t> packed = packed_red_square();

    sharp::Found c;

    c.w = c.h = 4;
    c.scale = 2;
    c.atlas = atlas;
    c.glyphs = {{2, 0, 2, 2, 0.0f, 0.0f, 4.0f, 4.0f}, {0, 0, 2, 2, 1.0f, 1.0f, 2.0f, 2.0f}};
    // The cell starts grey and half opaque everywhere.
    std::vector<std::uint8_t> cell = grey_cell(8);

    sharp::draw_glyphs(c, 8, 4, packed.data(), 8, 8, cell.data());
    const auto at = [&](int x, int y) {
        return &cell[(static_cast<std::size_t>(y) * 8 + x) * 4];
    };

    // Every pixel of the cell, row by row: the red square's glyph lands in the middle, the rest
    // stays grey.
    for (int pixel = 0; pixel < 8 * 8; ++pixel) {
        const int x = pixel % 8;
        const int y = pixel / 8;
        const bool red = x >= 2 && x < 6 && y >= 2 && y < 6;

        CHECK(at(x, y)[0] == (red ? 250 : 60) && at(x, y)[1] == (red ? 0 : 60));
        CHECK(at(x, y)[3] == 0x80);
    }

    // No atlas: nothing drawn.
    c.atlas = nullptr;
    std::vector<std::uint8_t> same = cell;

    sharp::draw_glyphs(c, 8, 4, packed.data(), 8, 8, same.data());
    CHECK(same == cell);
}

// A key's own picture from a pack takes its place whole: the cell is cleared where the part goes,
// so a smaller key shows no game key around it; a clear part leaves the cell be.
void test_a_pack_key_replaces_the_game_key() {
    // The atlas, 2 x 2: the key's box.
    auto atlas = std::make_shared<sharp::Picture>();

    atlas->width = atlas->height = 2;
    atlas->pixels.assign(std::size_t{2} * 2 * 4, 0);
    // The pack's key: only its top left texel.
    std::vector<std::uint8_t> packed(std::size_t{2} * 2 * 4, 0);

    packed[0] = 250;
    packed[3] = 0x80;
    sharp::Found c;

    c.w = c.h = 2;
    c.scale = 2;
    c.atlas = atlas;
    c.glyphs = {{0, 0, 2, 2, 0.0f, 0.0f, 2.0f, 2.0f, true}};
    // The cell starts as the game's key, grey and half opaque.
    std::vector<std::uint8_t> cell = grey_cell(4);

    const std::vector<std::uint8_t> game = cell;

    sharp::draw_glyphs(c, 2, 2, packed.data(), 4, 4, cell.data());
    // The far corner of the cell is clear now; the near one is the pack's red.
    CHECK(cell[static_cast<std::size_t>((3 * 4 + 3) * 4) + 3] == 0);
    CHECK(cell[0] == 250 && cell[3] == 0x80);
    // A clear key in the pack: the game's key stays.
    std::vector<std::uint8_t> clear(std::size_t{2} * 2 * 4, 0);
    std::vector<std::uint8_t> kept = game;

    sharp::draw_glyphs(c, 2, 2, clear.data(), 4, 4, kept.data());
    CHECK(kept == game);
}

// Returns a copy of `atlas` with every square grey, as the dump's atlas.
std::shared_ptr<sharp::Picture> grey_atlas(const sharp::Picture& atlas) {
    auto shown = std::make_shared<sharp::Picture>(atlas);

    // Each pixel's colour bytes, three before its alpha.
    for (std::size_t i = 3; i < shown->pixels.size(); i += 4) {
        shown->pixels[i - 3] = shown->pixels[i - 2] = shown->pixels[i - 1] = 90;
        shown->pixels[i] = 128;
    }

    return shown;
}

// Returns a pack's 36 x 12 glyph atlas that draws only a vertical line in the sign's square.
sharp::Picture packed_sign() {
    sharp::Picture packed{36, 12, std::vector<std::uint8_t>(std::size_t{36} * 12 * 4, 0)};

    // A vertical line in the middle of the sign's square.
    for (int y = 2; y < 10; ++y) {
        packed.pixels[(static_cast<std::size_t>(y) * 36 + 18) * 4] = 255;
        packed.pixels[(static_cast<std::size_t>(y) * 36 + 18) * 4 + 3] = 128;
    }

    return packed;
}

// Returns a pack's 64 x 32 font, twice the game's size, with its glyph's left half filled.
sharp::Picture pack_font() {
    sharp::Picture hd{64, 32, std::vector<std::uint8_t>(std::size_t{64} * 32 * 4, 0)};

    // Every row of the pack's font.
    for (int y = 0; y < 32; ++y) {
        // The left half of the glyph's 32 pixels.
        for (int x = 0; x < 16; ++x) {
            hd.pixels[(static_cast<std::size_t>(y) * 64 + x) * 4 + 3] = 128;
        }
    }

    return hd;
}

// A pack's glyph atlas: a square it leaves clear takes the glyph from the pack's picture of the
// game font, else from the dump's atlas; a plate it leaves clear stays clear; what it draws stays.
void test_a_pack_atlas_fills_what_it_leaves_out() {
    // An atlas of two 12 x 12 squares: a letter (from font cell 0) and a sign, then a plate.
    const auto atlas = std::make_shared<sharp::Picture>(
        sharp::Picture{36, 12, std::vector<std::uint8_t>(std::size_t{36} * 12 * 4, 0)}
    );
    // The dump's atlas: every square grey.
    const auto shown = grey_atlas(*atlas);

    const auto font = std::make_shared<sharp::GlyphFont>();

    font->width = 32;
    font->height = 16;
    font->rgba.assign(std::size_t{32} * 16 * 4, 0);
    font->glyphs.push_back({0, 0, 16, 16, 0, 0, 12, 12});
    sharp::Found c;

    c.atlas = atlas;
    c.shown = shown;
    c.font = font;
    c.glyphs =
        {{0, 0, 12, 12, 0, 0, 4, 4, false},
         {12, 0, 12, 12, 0, 0, 4, 4, false},
         {24, 0, 12, 12, 0, 0, 8, 8, true}};
    const std::vector<sharp::Found> cells{c};

    const auto alpha = [](const sharp::Picture& p, int x, int y) {
        return p.pixels[(static_cast<std::size_t>(y) * p.width + x) * 4 + 3];
    };
    sharp::Picture out;

    // No picture of either: the game's atlas.
    CHECK(!sharp::packed_atlas(cells, nullptr, nullptr, out));

    // The pack's atlas draws only the sign: the letter comes from the dump, the plate stays clear.
    const sharp::Picture packed = packed_sign();

    CHECK(sharp::packed_atlas(cells, &packed, nullptr, out));
    CHECK(out.width == 36 && out.height == 12);
    CHECK(alpha(out, 6, 6) == 128 && out.pixels[(std::size_t{6} * 36 + 6) * 4] == 90);
    CHECK(alpha(out, 18, 6) == 128 && alpha(out, 14, 6) == 0);
    CHECK(alpha(out, 30, 6) == 0);

    // The pack's font, twice the game's size, with its glyph's left half filled: the letter's
    // square is drawn from it, large enough for its texels, white with a grey edge after it.
    const sharp::Picture hd = pack_font();

    CHECK(sharp::packed_atlas(cells, &packed, &hd, out));
    // 32 font pixels a glyph cell over 12 atlas pixels.
    CHECK(out.width == 96 && out.height == 32);
    CHECK(alpha(out, 4, 16) == 128 && out.pixels[(std::size_t{16} * 96 + 4) * 4] == 255);
    // Just past the glyph: its grey edge; far past it: clear.
    CHECK(alpha(out, 17, 16) == 128 && out.pixels[(std::size_t{16} * 96 + 17) * 4] == 128);
    CHECK(alpha(out, 28, 16) == 0);
    // The sign stays the pack's, scaled.
    CHECK(alpha(out, 48, 16) > 0);

    // Without the pack's atlas, the pack's font alone still draws the letter.
    CHECK(sharp::packed_atlas(cells, nullptr, &hd, out));
    CHECK(alpha(out, 4, 16) == 128 && out.pixels[(std::size_t{16} * 96 + 40) * 4] == 90);
}

}  // namespace

// Runs the tests in order and prints that they passed.
int main() {
    test_owners_are_kept_apart();
    test_the_first_is_drawn_on_top();
    test_the_game_texels_come_back();
    test_glyphs_from_an_atlas();
    test_a_pack_key_replaces_the_game_key();
    test_a_pack_atlas_fills_what_it_leaves_out();
    std::puts("sharp_cells: ok");

    return openrac::test::result();
}
