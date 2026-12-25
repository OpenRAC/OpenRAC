// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pictures the game makes of two others and a mask (polaris/assets/textures/masked_pictures.h): the made
// picture is found by its bytes, and two pictures of any size are put together by the mask.
#include <cstdint>
#include <vector>

#include "polaris/assets/textures/masked_pictures.h"
#include "tests/check.h"

namespace {

using openrac::renderer::Rgba8Image;
namespace masked_pictures = openrac::renderer::masked_pictures;

// The bytes of one picture: 16, so the mask is two bytes.
constexpr int kBytes = 16;

// A picture of `width` x `height` texels, each of red `red`.
Rgba8Image solid(int width, int height, std::uint8_t red) {
    Rgba8Image image(width, height);

    // Every texel red, opaque as the GS reads it.
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        image.pixels[i] = red;
        image.pixels[i + 3] = 0x80;
    }

    return image;
}

// The made picture is found by its bytes, made as the game does (lowest mask bit first).
void test_find_by_made_bytes() {
    masked_pictures::forget();

    const std::vector<std::uint8_t> set(kBytes, 7);
    const std::vector<std::uint8_t> clear(kBytes, 3);
    const std::vector<std::uint8_t> mask{0x01, 0x80};

    masked_pictures::add(set, clear, mask);

    std::vector<std::uint8_t> made(kBytes, 3);

    made[0] = 7;
    made[15] = 7;
    const auto found = masked_pictures::find(made);

    CHECK(found != nullptr);
    CHECK(found->from_set[0] == 1 && found->from_set[1] == 0 && found->from_set[15] == 1);
    CHECK(masked_pictures::find(clear) == nullptr);
}

// A mask of the wrong size keeps nothing.
void test_wrong_mask_keeps_nothing() {
    masked_pictures::forget();

    const std::vector<std::uint8_t> set(kBytes, 7);
    const std::vector<std::uint8_t> mask{0xFF};

    masked_pictures::add(set, set, mask);
    CHECK(masked_pictures::find(set) == nullptr);
}

// Two pictures, one twice as big, are put together at the larger size by the game's mask.
void test_put_together_at_larger_size() {
    const Rgba8Image set = solid(4, 4, 200);
    const Rgba8Image clear = solid(2, 2, 50);
    // The game's picture is 2 x 2: its left column from `set`.
    const std::vector<std::uint8_t> from_set{1, 0, 1, 0};
    const Rgba8Image out = masked_pictures::put_together(set, clear, from_set, 2, 2);

    CHECK(out.width == 4 && out.height == 4);
    CHECK(out.pixels[0] == 200);
    CHECK(out.pixels[std::size_t{1 * 4 + 1} * 4] == 200);
    CHECK(out.pixels[std::size_t{3 * 4 + 2} * 4] == 50);
    CHECK(out.pixels[std::size_t{0 * 4 + 3} * 4] == 50);
}

// A mask that does not cover the game's picture gives no picture.
void test_put_together_wrong_mask() {
    const Rgba8Image picture = solid(2, 2, 1);
    const std::vector<std::uint8_t> from_set{1, 0};

    CHECK(masked_pictures::put_together(picture, picture, from_set, 2, 2).pixels.empty());
}

}  // namespace

// Runs the tests in order; returns 1 when a check failed.
int main() {
    test_find_by_made_bytes();
    test_wrong_mask_keeps_nothing();
    test_put_together_at_larger_size();
    test_put_together_wrong_mask();

    return openrac::test::result();
}
