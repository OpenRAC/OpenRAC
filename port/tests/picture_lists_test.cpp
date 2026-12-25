// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests program::PictureLists (game/common/program/picture_lists.h): which sends one picture goes
// on over when the game said its picture spans its sends. The expected values follow from the rule
// its header states and from Up Your Arsenal's measured split-screen sends.

#include <cstddef>

#include "game/common/program/picture_lists.h"
#include "tests/check.h"

namespace {

using openrac::program::kMostPictureLists;
using openrac::program::PictureLists;

// Without the game's word every send ends the picture.
void test_sends_end_the_picture_by_default() {
    PictureLists lists;

    CHECK(!lists.send_within());
}

// Up Your Arsenal's two-player frame: a header list, player 0's view, then player 1's view with the
// 2D. Both later sends are within the picture, and the blank ends it with the game's word.
void test_split_screen_frame_goes_on_over_its_sends() {
    PictureLists lists;

    lists.span_sends();
    CHECK(lists.send_within());
    lists.span_sends();  // The second player's layout says it again.
    CHECK(lists.send_within());
    lists.end();
    CHECK(!lists.send_within());
}

// A picture that never meets a vertical blank ends at a send after kMostPictureLists lists.
void test_picture_ends_after_the_most_lists() {
    PictureLists lists;

    lists.span_sends();

    // Fills the picture up to its most lists, each still within it.
    for (std::size_t n = 0; n < kMostPictureLists; ++n) {
        CHECK(lists.send_within());
    }

    CHECK(!lists.send_within());
    lists.end();
    lists.span_sends();
    CHECK(lists.send_within());
}

}  // namespace

// Runs the tests in order.
int main() {
    test_sends_end_the_picture_by_default();
    test_split_screen_frame_goes_on_over_its_sends();
    test_picture_ends_after_the_most_lists();

    return openrac::test::result();
}
