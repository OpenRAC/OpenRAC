// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's output (game/common/frontend/photo_output.h): each size and shape gives the exact
// pixels the panel shows, the frame holds the photo, and a device's limits shrink both.
// The expected sizes are arithmetic on the size's short side and the shape's aspect.

#include "check.h"
#include "game/common/frontend/photo_output.h"

namespace {

namespace out = openrac::frontend::photo_output;

constexpr out::Limits kDesktop{16'384, 40.0e6};  // a desktop GPU and the desktop's pixel budget
constexpr int kWindow = 0;                       // kSizes: the window's own size
constexpr int kFullHd = 3;                       // kSizes: 1080 on the short side
constexpr int k4K = 5;                           // kSizes: 2160 on the short side
constexpr int k8K = 7;                           // kSizes: 4320 on the short side
constexpr int kPicture = 0;                      // kShapes: the picture's own shape
constexpr int kWide = 1;                         // 16:9
constexpr int kSquare = 5;                       // 1:1
constexpr int kTall = 7;                         // 9:16
constexpr int kUltra = 8;                        // 21:9

// Checks that a size names the photo's short side, whatever the shape.
void test_sizes_name_the_short_side() {
    const out::Plan uhd = out::plan(k4K, kWide, 1920, 1080, kDesktop);

    CHECK(uhd.width == 3840 && uhd.height == 2160);
    CHECK(uhd.frame_width == 3840 && uhd.frame_height == 2160);
    CHECK(!uhd.limited);

    const out::Plan square = out::plan(k4K, kSquare, 1920, 1080, kDesktop);

    CHECK(square.width == 2160 && square.height == 2160);
    CHECK(square.frame_height >= 2160);

    const out::Plan tall = out::plan(kFullHd, kTall, 1920, 1080, kDesktop);

    CHECK(tall.width == 1080 && tall.height == 1920);
    CHECK(tall.frame_width >= 1080 && tall.frame_height >= 1920);

    const out::Plan ultra = out::plan(k4K, kUltra, 2560, 1440, kDesktop);

    CHECK(ultra.width == 5040 && ultra.height == 2160);
    CHECK(ultra.frame_width >= 5040);
}

// Checks that a size below the window's draws a frame of that size, not the window's.
void test_a_smaller_size_draws_a_smaller_frame() {
    const out::Plan hd = out::plan(kFullHd, kPicture, 3840, 2160, kDesktop);

    CHECK(hd.width == 1920 && hd.height == 1080);
    CHECK(hd.frame_width == 1920 && hd.frame_height == 1080);
}

// Checks that the window's size takes the window's pixels, cut to the shape, with no frame of its own.
void test_the_window_size_reads_the_window() {
    const out::Plan own = out::plan(kWindow, kPicture, 1600, 900, kDesktop);

    CHECK(own.width == 1600 && own.height == 900);
    CHECK(own.frame_width == 0);

    const out::Plan square = out::plan(kWindow, kSquare, 1600, 900, kDesktop);

    CHECK(square.width == 900 && square.height == 900);
}

// Checks that a device's pixel budget or largest texture shrinks the photo and keeps its shape.
void test_limits_shrink_the_photo() {
    const out::Plan phone = out::plan(k8K, kWide, 1920, 1080, {8192, 16.0e6});

    CHECK(phone.limited);
    CHECK(phone.frame_width * static_cast<double>(phone.frame_height) <= 16.0e6);
    CHECK(phone.width <= phone.frame_width && phone.height <= phone.frame_height);
    CHECK(phone.width * 9 / 16 == phone.height || phone.width * 9 / 16 + 1 == phone.height);

    const out::Plan small_gpu = out::plan(k8K, kWide, 1920, 1080, {4096, 40.0e6});

    CHECK(small_gpu.limited && small_gpu.frame_width <= 4096);
}

// Checks that an empty picture gives no photo.
void test_no_picture_no_photo() {
    const out::Plan none = out::plan(k4K, kWide, 0, 0, kDesktop);

    CHECK(none.width == 0 && none.frame_width == 0);
}

// Checks that a shape narrower than the picture puts bars at its sides, and the picture's own none.
void test_bars_cut_to_the_shape() {
    const auto sides = out::bars(kSquare, 16.0f / 9.0f);

    CHECK(sides[0] > 0.2f && sides[0] == sides[1] && sides[2] == 0.0f);
    CHECK(out::bars(kPicture, 16.0f / 9.0f)[0] == 0.0f);
}

}  // namespace

int main() {
    test_sizes_name_the_short_side();
    test_a_smaller_size_draws_a_smaller_frame();
    test_the_window_size_reads_the_window();
    test_limits_shrink_the_photo();
    test_no_picture_no_photo();
    test_bars_cut_to_the_shape();

    return openrac::test::result();
}
