// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A row of tabs in a fixed room (the desktop menu's bar, the drawer's sections): how wide each tab
// is and where it sits, so labels never touch or overlap on a narrow screen. Pure arithmetic, no
// ImGui, so a test can check it.

#pragma once

#include <span>
#include <vector>

namespace openrac::frontend::debug_overlay {

struct TabStrip {
    std::vector<float> x;   // each tab's left edge, from the strip's left, before any slide
    std::vector<float> w;   // each tab's width
    float total = 0.0f;     // the whole row's width
    bool overflow = false;  // wider than the room: the row slides (tab_strip_slide)
};

// Lays out tabs whose labels are `text` wide, `gap` apart, in `room`. Each tab gets the label plus
// padding between `pad_min` and `pad_max` (split on both sides).
// `fill`: the row spans the whole room (a segmented control): equal tabs when the widest label
// fits, else tabs as wide as their labels with the spare room shared out.
// When even `pad_min` does not fit, the tabs keep `pad_min` and the row overflows.
TabStrip lay_out_tabs(
    std::span<const float> text, float room, float gap, float pad_min, float pad_max, bool fill
);

// How far an overflowing row slides left so tab `lit` sits in view, centred where it can be;
// 0 when the row fits.
float tab_strip_slide(const TabStrip& strip, int lit, float room);

// How much of a tab at `left`..`right` (after the slide) is inside 0..`room`, from 0 to 1: a tab
// cut by the strip's edge fades out by that much.
float tab_strip_shown(float left, float right, float room);

}  // namespace openrac::frontend::debug_overlay
