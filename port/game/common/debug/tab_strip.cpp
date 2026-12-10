// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The tab row of tab_strip.h: the widths and places of a row of tabs in a fixed room.

#include "tab_strip.h"

#include <algorithm>

namespace openrac::frontend::debug_overlay {

TabStrip lay_out_tabs(
    std::span<const float> text, float room, float gap, float pad_min, float pad_max, bool fill
) {
    TabStrip strip;
    const std::size_t n = text.size();

    // No tabs make an empty row.
    if (n == 0) {
        return strip;
    }

    float labels = 0.0f;
    float widest = 0.0f;

    // The labels' total width and the widest one decide which layout fits.
    for (const float t : text) {
        labels += t;
        widest = std::max(widest, t);
    }

    const float gaps = gap * static_cast<float>(n - 1);
    const float count = static_cast<float>(n);
    // The padding every tab can have in the room, the same for all.
    const float spare = (room - labels - gaps) / count;

    strip.w.resize(n);

    // Not even the least padding fits beside the full labels.
    if (spare < pad_min) {
        // Smaller labels, each still with the least padding, filling the room exactly.
        const float space = room - gaps - pad_min * count;

        // A row of empty labels has nothing to shrink.
        strip.text_scale = labels > 0.0f ? std::clamp(space / labels, 0.0f, 1.0f) : 1.0f;

        // Each tab is its shrunk label and the least padding.
        for (std::size_t i = 0; i < n; ++i) {
            strip.w[i] = text[i] * strip.text_scale + pad_min;
        }
    } else if (fill && (room - gaps) / count >= widest + pad_min) {
        // Equal tabs, as a segmented control looks best.
        std::fill(strip.w.begin(), strip.w.end(), (room - gaps) / count);
    } else {
        // A filling row shares all the spare room; any other row stops at the most padding.
        const float pad = fill ? spare : std::min(spare, pad_max);

        // Each tab is its label and the padding.
        for (std::size_t i = 0; i < n; ++i) {
            strip.w[i] = text[i] + pad;
        }
    }

    strip.x.resize(n);
    float at = 0.0f;

    // The tabs sit one after another, `gap` apart.
    for (std::size_t i = 0; i < n; ++i) {
        strip.x[i] = at;
        at += strip.w[i] + gap;
    }

    strip.total = at - gap;

    return strip;
}

float centred_scroll(const TabStrip& strip, std::size_t tab, float room) {
    // No such tab (the row changed under it): the row stays at its start.
    if (tab >= strip.x.size()) {
        return 0.0f;
    }

    const float middle = strip.x[tab] + strip.w[tab] * 0.5f;

    return std::clamp(middle - room * 0.5f, 0.0f, std::max(0.0f, strip.total - room));
}

}  // namespace openrac::frontend::debug_overlay
