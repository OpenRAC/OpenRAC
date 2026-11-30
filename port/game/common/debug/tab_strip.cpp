// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "tab_strip.h"

#include <algorithm>

namespace openrac::frontend::debug_overlay {

TabStrip lay_out_tabs(
    std::span<const float> text, float room, float gap, float pad_min, float pad_max, bool fill
) {
    TabStrip strip;
    const std::size_t n = text.size();
    if (n == 0) {
        return strip;
    }
    float labels = 0.0f;
    float widest = 0.0f;
    for (const float t : text) {
        labels += t;
        widest = std::max(widest, t);
    }
    const float gaps = gap * static_cast<float>(n - 1);
    const float count = static_cast<float>(n);
    // The padding every tab can have in the room, the same for all.
    const float spare = (room - labels - gaps) / count;
    strip.w.resize(n);
    if (spare < pad_min) {
        strip.overflow = true;
        for (std::size_t i = 0; i < n; ++i) {
            strip.w[i] = text[i] + pad_min;
        }
    } else if (fill && (room - gaps) / count >= widest + pad_min) {
        // Equal tabs, as a segmented control looks best.
        std::fill(strip.w.begin(), strip.w.end(), (room - gaps) / count);
    } else {
        const float pad = fill ? spare : std::min(spare, pad_max);
        for (std::size_t i = 0; i < n; ++i) {
            strip.w[i] = text[i] + pad;
        }
    }
    strip.x.resize(n);
    float at = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        strip.x[i] = at;
        at += strip.w[i] + gap;
    }
    strip.total = at - gap;
    return strip;
}

float tab_strip_slide(const TabStrip& strip, int lit, float room) {
    if (!strip.overflow || strip.x.empty()) {
        return 0.0f;
    }
    const std::size_t i =
        static_cast<std::size_t>(std::clamp(lit, 0, static_cast<int>(strip.x.size()) - 1));
    const float centre = strip.x[i] + strip.w[i] * 0.5f;
    return std::clamp(centre - room * 0.5f, 0.0f, std::max(0.0f, strip.total - room));
}

float tab_strip_shown(float left, float right, float room) {
    if (right <= left) {
        return 0.0f;
    }
    const float in = std::min(right, room) - std::max(left, 0.0f);
    return std::clamp(in / (right - left), 0.0f, 1.0f);
}

}  // namespace openrac::frontend::debug_overlay
