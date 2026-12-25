// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's scale (game/common/debug/ui_scale.h): 1 on a 1080p desktop, larger on a 4K
// one or where the system scales its content, and a phone's by its density alone.

#include "check.h"
#include "game/common/debug/ui_scale.h"

int main() {
    using openrac::frontend::debug_overlay::ui_scale;
    // 1080p at 100 %: as it always was.
    CHECK(ui_scale(1.0f, 1.0f, 1080, true) == 1.0f);
    // Smaller than 1080p never shrinks it.
    CHECK(ui_scale(1.0f, 1.0f, 720, true) == 1.0f);
    // 4K at 100 % and at 150 % (Windows: window units are pixels).
    CHECK(ui_scale(1.0f, 1.0f, 2160, true) == 2.0f);
    CHECK(ui_scale(1.5f, 1.0f, 2160, true) == 2.0f);
    // 1440p, a quarter step at a time.
    CHECK(ui_scale(1.0f, 1.0f, 1440, true) == 1.25f);
    // 1080p at 200 % (a small 4K laptop).
    CHECK(ui_scale(2.0f, 1.0f, 1080, true) == 2.0f);
    // macOS Retina: window units are points, the pixels already doubled.
    CHECK(ui_scale(2.0f, 2.0f, 1117, true) == 1.0f);
    // A phone: its density only, however tall its screen.
    CHECK(ui_scale(3.0f, 1.0f, 2400, false) == 3.0f);
    CHECK(ui_scale(1.0f, 1.0f, 2400, false) == 1.0f);
    // Menu size on top: 4K at 150 % of Auto, 1080p at 60 %.
    CHECK(ui_scale(1.0f, 1.0f, 2160, true, 150) == 3.0f);
    CHECK(ui_scale(1.0f, 1.0f, 1080, true, 60) == 0.6f);
    // Unknown values fall back to 1.
    CHECK(ui_scale(0.0f, 0.0f, 0, true) == 1.0f);

    using openrac::frontend::debug_overlay::full_screen_scale;
    // A screen that fills its window grows with it.
    CHECK(full_screen_scale(1920.0f, 1080.0f, 1.0f) == 1.8f);
    CHECK(full_screen_scale(3840.0f, 2160.0f, 1.0f) == 3.6f);
    CHECK(full_screen_scale(2560.0f, 1440.0f, 1.0f) == 2.4f);
    CHECK(full_screen_scale(1280.0f, 720.0f, 1.0f) == 1.2f);
    CHECK(full_screen_scale(3440.0f, 1080.0f, 1.0f) == 1.8f);
    // A phone keeps its own scale on its side, and what its width holds upright.
    CHECK(full_screen_scale(2400.0f, 1080.0f, 3.0f) == 3.0f);
    CHECK(full_screen_scale(920.0f, 2400.0f, 3.0f) == 2.0f);
    // A small window: the least scale while the texts fit, then less.
    CHECK(full_screen_scale(640.0f, 480.0f, 1.0f) == 1.0f);
    CHECK(full_screen_scale(960.0f, 240.0f, 1.0f) == 0.8f);

    return openrac::test::result();
}
