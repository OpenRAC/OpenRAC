// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A row of tabs in a fixed room (the desktop menu's bar, the drawer's sections): how wide each tab
// is and where it sits, so labels never touch or overlap on a narrow screen. Pure arithmetic, no
// ImGui, so a test can check it.

#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace openrac::frontend::debug_overlay {

// The laid-out row: each tab's place and width, and how much its labels shrink.
struct TabStrip {
    std::vector<float> x;     // each tab's left edge, from the strip's left
    std::vector<float> w;     // each tab's width
    float total = 0.0f;       // the whole row's width
    float text_scale = 1.0f;  // below 1 when the labels are drawn smaller to fit
};

// Lays out tabs whose labels are `text` wide, `gap` apart, in `room`. Each tab gets the label plus
// padding between `pad_min` and `pad_max` (split on both sides).
// `fill`: the row spans the whole room (a segmented control): equal tabs when the widest label
// fits, else tabs as wide as their labels with the spare room shared out.
// When even `pad_min` does not fit, the labels shrink (text_scale) until every tab fits whole:
// no tab is ever cut or hidden.
TabStrip lay_out_tabs(
    std::span<const float> text, float room, float gap, float pad_min, float pad_max, bool fill
);

// How far a row wider than `room` scrolls so tab `tab` sits in its middle: never past either end,
// so the first and last tabs rest at the row's edges.
float centred_scroll(const TabStrip& strip, std::size_t tab, float room);

}  // namespace openrac::frontend::debug_overlay
