// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's sharper cells (polaris/assets/textures/sharp_cells.h) of several owners: the built-ins'
// and each mod's pages kept apart, the matching pages of one scale drawn together, the first on
// top, and one owner's change leaving the others'.
// The textures and pictures are made up; each expected red is a grey or texel value set below.
#include <algorithm>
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
sharp::Picture packed_red_square() {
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

    return {8, 4, packed};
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
    const sharp::Picture packed = packed_red_square();

    sharp::Found c;

    c.w = c.h = 4;
    c.scale = 2;
    c.atlas = atlas;
    c.glyphs = {{2, 0, 2, 2, 0.0f, 0.0f, 4.0f, 4.0f}, {0, 0, 2, 2, 1.0f, 1.0f, 2.0f, 2.0f}};
    // The cell starts grey and half opaque everywhere.
    std::vector<std::uint8_t> cell = grey_cell(8);

    sharp::draw_glyphs(c, {&packed}, 8, 8, cell.data());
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

    sharp::draw_glyphs(c, {&packed}, 8, 8, same.data());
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
    sharp::Picture packed = *atlas;

    packed.pixels[0] = 250;
    packed.pixels[3] = 0x80;
    sharp::Found c;

    c.w = c.h = 2;
    c.scale = 2;
    c.atlas = atlas;
    c.glyphs = {{0, 0, 2, 2, 0.0f, 0.0f, 2.0f, 2.0f, true}};
    // The cell starts as the game's key, grey and half opaque.
    std::vector<std::uint8_t> cell = grey_cell(4);

    const std::vector<std::uint8_t> game = cell;

    sharp::draw_glyphs(c, {&packed}, 4, 4, cell.data());
    // The far corner of the cell is clear now; the near one is the pack's red.
    CHECK(cell[static_cast<std::size_t>((3 * 4 + 3) * 4) + 3] == 0);
    CHECK(cell[0] == 250 && cell[3] == 0x80);
    // A clear key in the pack: the game's key stays.
    const sharp::Picture clear = *atlas;
    std::vector<std::uint8_t> kept = game;

    sharp::draw_glyphs(c, {&clear}, 4, 4, kept.data());
    CHECK(kept == game);
}

// Returns an opaque grey `side` x `side` picture of `grey`, its left half alone when `half`.
sharp::Picture filled(int side, std::uint8_t grey, bool half) {
    sharp::Picture p{side, side, {}};

    // Every texel, row by row.
    for (int i = 0; i < side * side; ++i) {
        const bool on = !half || i % side < side / 2;

        p.pixels
            .insert(p.pixels.end(), {grey, grey, grey, static_cast<std::uint8_t>(on ? 0x80 : 0)});
    }

    return p;
}

// A glyph of the game's font: sharp from the game's own texels without a pack's font, and from the
// pack's at its size with it, its colour next to the game's letters', the edge half a grey after it.
void test_glyphs_from_the_font() {
    // The game's font: one glyph, the left half of its cell, of grey 100.
    const sharp::Picture game = filled(16, 100, true);
    auto font = std::make_shared<sharp::GlyphFont>();

    font->width = font->height = 16;
    font->rgba = game.pixels;
    font->glyphs = {{0, 0, 16, 16}};
    sharp::Found c;

    c.w = c.h = 16;
    c.scale = 2;
    c.font = font;
    c.white = {200, 200, 200};
    c.edge = {90, 90, 90};
    c.glyphs = {{0, 0, 0, 0, 0.0f, 0.0f, 16.0f, 16.0f, false, 0}};
    const auto row = [&](const sharp::PackPictures& pack) {
        std::vector<std::uint8_t> cell = grey_cell(32);

        sharp::draw_glyphs(c, pack, 32, 32, cell.data());
        return cell;
    };
    // The red of a texel in the middle row.
    const auto at = [](const std::vector<std::uint8_t>& cell, int x) {
        return int{cell[(std::size_t{16} * 32 + static_cast<std::size_t>(x)) * 4]};
    };

    // White up to the middle, the edge one font texel (2 pixels) past it, then the key.
    const auto own = row({});

    CHECK(at(own, 4) == 200 && at(own, 14) == 200);
    CHECK(at(own, 16) == 90 && at(own, 17) == 90 && at(own, 20) == 60);

    // A pack's font four times as big, twice as dark as the game's letters: half the white.
    const sharp::Picture dark = filled(64, 50, true);

    CHECK(at(row({.font = &dark}), 4) == 100 && at(row({.font = &dark}), 20) == 60);
    // Brighter than the game's letters: the white, no more.
    const sharp::Picture bright = filled(64, 250, true);

    CHECK(at(row({.font = &bright}), 4) == 200);

    // Mirrored, the other half; two copies, 4 texels apart, both drawn.
    font->glyphs = {{0, 0, 16, 16, true, 0, 0}};
    CHECK(at(row({}), 4) == 60 && at(row({}), 28) == 200);
    font->glyphs = {{0, 0, 16, 4, false, 2, 8}};
    const auto twice = row({});

    const auto down = [&](int y) {
        return int{twice[(static_cast<std::size_t>(y) * 32 + 4) * 4]};
    };

    CHECK(down(8) == 200 && down(14) == 60 && down(20) == 200 && down(28) == 60);
}

// A square a pack leaves as the dump has it is drawn sharp, as one it leaves clear; one it changes
// is drawn as the pack has it.
void test_a_square_as_dumped_stays() {
    auto shown = std::make_shared<sharp::Picture>(filled(16, 255, true));
    sharp::Found c;

    c.w = c.h = 16;
    c.scale = 2;
    c.atlas = shown;
    c.shown = shown;
    c.white = {200, 200, 200};
    c.glyphs = {{0, 0, 16, 16, 0.0f, 0.0f, 16.0f, 16.0f}};
    const auto red = [&](const sharp::Picture& atlas) {
        std::vector<std::uint8_t> cell = grey_cell(32);

        sharp::draw_glyphs(c, {&atlas}, 32, 32, cell.data());
        return int{cell[(std::size_t{16} * 32 + 4) * 4]};
    };
    sharp::Picture clear = *shown;

    std::fill(clear.pixels.begin(), clear.pixels.end(), std::uint8_t{0});
    CHECK(red(*shown) == 200 && red(clear) == 200);
    CHECK(red(filled(16, 30, true)) == 30);
}

}  // namespace

// Runs the tests in order and prints that they passed.
int main() {
    test_owners_are_kept_apart();
    test_the_first_is_drawn_on_top();
    test_the_game_texels_come_back();
    test_glyphs_from_an_atlas();
    test_a_pack_key_replaces_the_game_key();
    test_glyphs_from_the_font();
    test_a_square_as_dumped_stays();
    std::puts("sharp_cells: ok");

    return openrac::test::result();
}
