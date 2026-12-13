// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's tab rows (game/common/debug/tab_strip.h): tabs never closer than their least padding,
// equal cells when they fit, and labels that shrink so no tab is ever cut.

#include <array>
#include <cmath>

#include "check.h"
#include "game/common/debug/tab_strip.h"

namespace {

using namespace openrac::frontend::debug_overlay;

// Returns whether `a` and `b` agree to a thousandth of a pixel.
bool near(float a, float b) {
    return std::abs(a - b) < 0.001f;
}

// Checks that a row with room to spare gives each tab its label and the most padding.
void test_fits_with_wide_padding() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    // Plenty of room: each tab is its label plus the most padding, left to right.
    const TabStrip s = lay_out_tabs(text, 1000.0f, 6.0f, 16.0f, 28.0f, false);

    CHECK(near(s.w[0], 68.0f) && near(s.w[1], 88.0f) && near(s.w[2], 78.0f));
    CHECK(near(s.x[1], 68.0f + 6.0f));
    CHECK(near(s.total, 68.0f + 88.0f + 78.0f + 12.0f));
}

// Checks that padding shrinks toward its least before the row overflows.
void test_padding_shrinks_before_overflow() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    // 150 of labels, 12 of gaps: 60 left is 20 a tab, between the least and the most.
    const TabStrip s = lay_out_tabs(text, 222.0f, 6.0f, 16.0f, 28.0f, false);

    CHECK(near(s.w[0], 60.0f));
    CHECK(near(s.total, 222.0f));
}

// Checks that a filled row gives every tab an equal cell when the labels fit.
void test_fill_prefers_equal_cells() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    const TabStrip s = lay_out_tabs(text, 300.0f, 0.0f, 14.0f, 1e9f, true);

    CHECK(near(s.w[0], 100.0f) && near(s.w[1], 100.0f) && near(s.w[2], 100.0f));
    // Too tight for equal cells (the widest needs 74): cells follow their labels, room shared out.
    const TabStrip t = lay_out_tabs(text, 210.0f, 0.0f, 14.0f, 1e9f, true);

    CHECK(near(t.w[0], 60.0f) && near(t.w[1], 80.0f) && near(t.w[2], 70.0f));
    CHECK(near(t.total, 210.0f));
}

// Checks that labels shrink when even the least padding does not fit.
void test_labels_shrink_when_nothing_fits() {
    const std::array<float, 4> text{50.0f, 50.0f, 50.0f, 50.0f};
    // 200 of labels and 40 of least padding in 150: the labels shrink to 110 / 200 of their size.
    const TabStrip s = lay_out_tabs(text, 150.0f, 0.0f, 10.0f, 1e9f, true);

    CHECK(near(s.text_scale, 110.0f / 200.0f));
    CHECK(near(s.total, 150.0f));

    // Every tab is whole inside the room.
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(s.x[i] >= 0.0f && s.x[i] + s.w[i] <= 150.0f + 0.001f);
        CHECK(near(s.w[i], 50.0f * s.text_scale + 10.0f));
    }

    // A row that fits keeps its labels' size.
    CHECK(near(lay_out_tabs(text, 400.0f, 0.0f, 10.0f, 1e9f, true).text_scale, 1.0f));
}

// Checks that a scrolled row centres the chosen tab, never past either end.
void test_centred_scroll_keeps_the_tab_in_view() {
    const std::array<float, 5> text{50.0f, 50.0f, 50.0f, 50.0f, 50.0f};
    // Five 100-wide tabs, 500 in all, in a room of 200.
    const TabStrip s = lay_out_tabs(text, 500.0f, 0.0f, 50.0f, 50.0f, false);

    // The middle tab (200 to 300) centred: the row scrolled by 150.
    CHECK(near(centred_scroll(s, 2, 200.0f), 150.0f));
    // The first and last tabs rest at the row's ends, not past them.
    CHECK(near(centred_scroll(s, 0, 200.0f), 0.0f));
    CHECK(near(centred_scroll(s, 4, 200.0f), 300.0f));
    // A row that fits never scrolls; a tab that is gone leaves the row at its start.
    CHECK(near(centred_scroll(s, 3, 600.0f), 0.0f));
    CHECK(near(centred_scroll(s, 9, 200.0f), 0.0f));
}

}  // namespace

int main() {
    test_fits_with_wide_padding();
    test_padding_shrinks_before_overflow();
    test_fill_prefers_equal_cells();
    test_labels_shrink_when_nothing_fits();
    test_centred_scroll_keeps_the_tab_in_view();
    lay_out_tabs({}, 100.0f, 0.0f, 1.0f, 1.0f, true);

    return openrac::test::result();
}
