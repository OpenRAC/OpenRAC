// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's tab rows (game/common/debug/tab_strip.h): tabs never closer than their least padding,
// equal cells when they fit, and an overflowing row slides to keep the open tab in view.

#include <array>
#include <cmath>

#include "check.h"
#include "game/common/debug/tab_strip.h"

namespace {

using namespace openrac::frontend::debug_overlay;

bool near(float a, float b) {
    return std::abs(a - b) < 0.001f;
}

void fits_with_wide_padding() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    // Plenty of room: each tab is its label plus the most padding, left to right.
    const TabStrip s = lay_out_tabs(text, 1000.0f, 6.0f, 16.0f, 28.0f, false);
    CHECK(!s.overflow);
    CHECK(near(s.w[0], 68.0f) && near(s.w[1], 88.0f) && near(s.w[2], 78.0f));
    CHECK(near(s.x[1], 68.0f + 6.0f));
    CHECK(near(s.total, 68.0f + 88.0f + 78.0f + 12.0f));
    CHECK(near(tab_strip_slide(s, 2, 1000.0f), 0.0f));
}

void padding_shrinks_before_overflow() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    // 150 of labels, 12 of gaps: 60 left is 20 a tab, between the least and the most.
    const TabStrip s = lay_out_tabs(text, 222.0f, 6.0f, 16.0f, 28.0f, false);
    CHECK(!s.overflow);
    CHECK(near(s.w[0], 60.0f));
    CHECK(near(s.total, 222.0f));
}

void fill_prefers_equal_cells() {
    const std::array<float, 3> text{40.0f, 60.0f, 50.0f};
    const TabStrip s = lay_out_tabs(text, 300.0f, 0.0f, 14.0f, 1e9f, true);
    CHECK(!s.overflow);
    CHECK(near(s.w[0], 100.0f) && near(s.w[1], 100.0f) && near(s.w[2], 100.0f));
    // Too tight for equal cells (the widest needs 74): cells follow their labels, room shared out.
    const TabStrip t = lay_out_tabs(text, 210.0f, 0.0f, 14.0f, 1e9f, true);
    CHECK(!t.overflow);
    CHECK(near(t.w[0], 60.0f) && near(t.w[1], 80.0f) && near(t.w[2], 70.0f));
    CHECK(near(t.total, 210.0f));
}

void overflow_slides_to_the_open_tab() {
    const std::array<float, 4> text{50.0f, 50.0f, 50.0f, 50.0f};
    const TabStrip s = lay_out_tabs(text, 150.0f, 0.0f, 10.0f, 1e9f, true);
    CHECK(s.overflow);
    CHECK(near(s.total, 240.0f));
    // The first tab: no slide. The third (centre 150): slid by 75. The last: the row's end.
    CHECK(near(tab_strip_slide(s, 0, 150.0f), 0.0f));
    CHECK(near(tab_strip_slide(s, 2, 150.0f), 75.0f));
    CHECK(near(tab_strip_slide(s, 3, 150.0f), 90.0f));
    // Every tab lies fully in view once slid to.
    for (int i = 0; i < 4; ++i) {
        const float slide = tab_strip_slide(s, i, 150.0f);
        CHECK(near(tab_strip_shown(s.x[i] - slide, s.x[i] - slide + s.w[i], 150.0f), 1.0f));
    }
}

void shown_part() {
    CHECK(near(tab_strip_shown(-30.0f, 30.0f, 100.0f), 0.5f));
    CHECK(near(tab_strip_shown(80.0f, 120.0f, 100.0f), 0.5f));
    CHECK(near(tab_strip_shown(120.0f, 160.0f, 100.0f), 0.0f));
    CHECK(near(tab_strip_shown(10.0f, 60.0f, 100.0f), 1.0f));
}

}  // namespace

int main() {
    fits_with_wide_padding();
    padding_shrinks_before_overflow();
    fill_prefers_equal_cells();
    overflow_slides_to_the_open_tab();
    shown_part();
    lay_out_tabs({}, 100.0f, 0.0f, 1.0f, 1.0f, true);
    return openrac::test::result();
}
