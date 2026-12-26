// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's game images (game/common/frontend/ui_images.h): 4-bit, 8-bit and 32-bit decodes,
// the 256-colour palette's stored order, pixels in the chip's order, the content hash and the cache's
// reuse.
#include <array>
#include <cstdint>
#include <vector>

#include "game/common/frontend/game_image_sources.h"
#include "game/common/frontend/ui_images.h"
#include "polaris/assets/textures/texture.h"
#include "tests/check.h"

namespace {

using openrac::frontend::decode_ui_image;
using openrac::frontend::UiImageCache;

// A palette whose entry i is the colour (i, i, i, 0x80), written in the order `stored(i)` gives.
template <std::size_t N, typename Order>
std::vector<std::uint8_t> grey_palette(Order stored) {
    std::vector<std::uint8_t> palette(N * 4);

    // Entry i goes to the slot the stored order puts it in.
    for (std::uint32_t i = 0; i < N; ++i) {
        const std::uint32_t at = stored(i);

        palette[at * 4 + 0] = static_cast<std::uint8_t>(i);
        palette[at * 4 + 1] = static_cast<std::uint8_t>(i);
        palette[at * 4 + 2] = static_cast<std::uint8_t>(i);
        palette[at * 4 + 3] = 0x80;
    }

    return palette;
}

// 4 bits a pixel: the low nibble is the first pixel.
void test_four_bits_low_nibble_first() {
    openrac_game_ui_image image{};

    image.width = 2;
    image.height = 1;
    image.bits = 4;
    image.palette = 1;
    const std::vector<std::uint8_t> pixels = {0x5A};
    const auto palette = grey_palette<16>([](std::uint32_t i) { return i; });
    const auto out = decode_ui_image(image, pixels, palette);

    CHECK(out.width == 2 && out.height == 1);
    CHECK(out.rgba.size() == 8);
    CHECK(out.rgba[0] == 0xA && out.rgba[4] == 0x5);
    CHECK(out.rgba[3] == 0x80);
}

// 8 bits a pixel through a palette in the game's stored order: entries 8-15 and 16-23 of each 32
// trade places.
void test_eight_bits_stored_palette() {
    openrac_game_ui_image image{};

    image.width = 4;
    image.height = 1;
    image.bits = 8;
    image.palette = 1;
    image.swizzled = 1;
    const std::vector<std::uint8_t> pixels = {3, 9, 17, 40};

    const auto palette = grey_palette<256>([](std::uint32_t i) {
        return ((i >> 3) & 1) != ((i >> 4) & 1) ? i ^ 0x18 : i;
    });
    const auto out = decode_ui_image(image, pixels, palette);

    CHECK(out.rgba.size() == 16);
    CHECK(out.rgba[0] == 3 && out.rgba[4] == 9 && out.rgba[8] == 17 && out.rgba[12] == 40);
}

// Pixels in the order of the console's chip, 8 bits and 4: rows come out.
void test_pixels_in_blocks() {
    openrac_game_ui_image image{};

    image.width = 16;
    image.height = 16;
    image.bits = 8;
    image.palette = 1;
    image.swizzled = OPENRAC_UI_SWIZZLED_PALETTE | OPENRAC_UI_SWIZZLED_PIXELS;
    std::vector<std::uint8_t> pixels(256);

    // Each byte is its own place in the data.
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<std::uint8_t>(i);
    }

    const auto palette = grey_palette<256>([](std::uint32_t i) {
        return ((i >> 3) & 1) != ((i >> 4) & 1) ? i ^ 0x18 : i;
    });
    const auto out = decode_ui_image(image, pixels, palette);

    // The first row begins with the first bytes of the first two 32-bit pixels, and its ninth texel is the
    // third byte of the first; the first pixel's second byte is two rows below.
    CHECK(out.rgba.size() == 1024);
    CHECK(out.rgba[0] == 0 && out.rgba[4] == 4 && out.rgba[32] == 2);
    CHECK(out.rgba[(2 * 16 + 4) * 4] == 1);

    // As rows, the same bytes are another picture, under another hash.
    openrac_game_ui_image rows = image;
    rows.swizzled = OPENRAC_UI_SWIZZLED_PALETTE;
    CHECK(decode_ui_image(rows, pixels, palette).rgba[32] == 8);
    CHECK(
        openrac::frontend::ui_image_hash(image, pixels, palette)
        != openrac::frontend::ui_image_hash(rows, pixels, palette)
    );

    // 4 bits: every texel is one of the data's, and each of the 32 by 32 comes once.
    image.width = 32;
    image.height = 32;
    image.bits = 4;
    std::vector<std::uint8_t> pairs(512, 0);
    pairs[0] = 0x21;
    const auto small =
        decode_ui_image(image, pairs, grey_palette<16>([](std::uint32_t i) { return i; }));
    int ones = 0;
    int twos = 0;

    // Only the first byte's two texels have a colour.
    for (std::size_t i = 0; i < small.rgba.size(); i += 4) {
        ones += small.rgba[i] == 1 ? 1 : 0;
        twos += small.rgba[i] == 2 ? 1 : 0;
    }

    CHECK(small.rgba.size() == 4096 && small.rgba[0] == 1 && ones == 1 && twos == 1);
}

// 32 bits a pixel: copied as they are; a short buffer decodes to nothing.
void test_thirty_two_bits_and_short_input() {
    openrac_game_ui_image image{};

    image.width = 1;
    image.height = 2;
    image.bits = 32;
    const std::vector<std::uint8_t> pixels = {1, 2, 3, 4, 5, 6, 7, 8};
    const auto out = decode_ui_image(image, pixels, {});

    CHECK(out.rgba == pixels);
    const auto cut = decode_ui_image(image, std::span(pixels).first(4), {});

    CHECK(cut.rgba.empty());
}

// The cache reads game memory by address, decodes once per content and follows changes from one
// tick to the next.
void test_cache_by_content() {
    std::vector<std::uint8_t> ram(0x1000);
    openrac_game_ui_image image{};

    image.pixels = 0x100;
    image.palette = 0x200;
    image.width = 8;
    image.height = 8;
    image.bits = 8;

    // Palette entry i at 0x200 is red i at alpha 0x80, so each index decodes to its own colour.
    for (int i = 0; i < 256; ++i) {
        ram[0x200 + i * 4] = static_cast<std::uint8_t>(i);
        ram[0x200 + i * 4 + 3] = 0x80;
    }

    ram[0x100] = 7;
    UiImageCache cache;
    const auto first = cache.find(ram, image);

    CHECK(first.image != nullptr);
    CHECK(first.image != nullptr && first.image->pixels[0] == 7);
    const auto again = cache.find(ram, image);

    CHECK(again.image == first.image && again.hash == first.hash);
    ram[0x120] = 9;  // between the first and last 16 bytes: a tick reads it once
    const auto same_tick = cache.find(ram, image);

    CHECK(same_tick.hash == first.hash);
    ram[0x100] = 8;  // its first bytes: read again, even in the same tick
    const auto rewritten = cache.find(ram, image);

    CHECK(rewritten.hash != first.hash);
    cache.next_tick();
    const auto changed = cache.find(ram, image);

    CHECK(changed.hash != first.hash);
    CHECK(changed.image != nullptr && changed.image->pixels[0] == 8);
    image.pixels = 0x2000;  // past the memory
    CHECK(cache.find(ram, image).image == nullptr);
}

// What the game handed over at an address stands in for what memory holds there later
// (openrac_game_image_keep: rac3's HUD bank, sent from a buffer it reuses); the indices and the
// palette in index order are kept for a PCSX2-format pack's names.
void test_kept_sources() {
    auto& sources = openrac::frontend::game_image_sources();

    sources.clear();
    std::vector<std::uint8_t> ram(0x1000, 0);
    openrac_game_ui_image image{};

    image.pixels = 0x100;
    image.palette = 0x200;
    image.width = 2;
    image.height = 2;
    image.bits = 8;
    image.swizzled = 1;

    // Palette entry i at 0x200 is red i at alpha 0x80, so each index decodes to its own colour.
    for (std::uint32_t i = 0; i < 256; ++i) {
        ram[0x200 + i * 4] = static_cast<std::uint8_t>(i);
        ram[0x200 + i * 4 + 3] = 0x80;
    }

    ram[0x100] = 3;
    sources.keep(ram, 0x100, 4);
    ram[0x100] = 9;  // the game reuses its buffer
    UiImageCache cache;

    cache.set_keep_indexed(true);
    const auto kept = cache.find(ram, image);

    CHECK(kept.image != nullptr && kept.image->pixels[0] == 3);
    CHECK(kept.indexed != nullptr && kept.indexed->indices[0] == 3);
    CHECK(kept.indexed != nullptr && kept.indexed->palette[11] == 0x80000013u);  // stored at 19
    // Handed over again: what it is now, even within the tick.
    sources.keep(ram, 0x100, 4);
    const auto again = cache.find(ram, image);

    CHECK(again.indexed != nullptr && again.indexed->indices[0] == 9);
    sources.clear();
}

}  // namespace

int main() {
    test_four_bits_low_nibble_first();
    test_eight_bits_stored_palette();
    test_pixels_in_blocks();
    test_thirty_two_bits_and_short_input();
    test_cache_by_content();
    test_kept_sources();

    return openrac::test::result();
}
