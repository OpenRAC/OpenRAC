// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The launcher's colours (ui_colors.h): reading OPENRAC_UI_COLORS over the defaults, and the mix
// and fade the drawer animates with.

#include "ui_colors.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>

#include "common/env.h"

namespace openrac::ui_colors {
namespace {

// "#RRGGBB" or "#RRGGBBAA".
std::optional<Color> hex(std::string_view text) {
    // Only the two forms app.css writes are read; anything else leaves the default.
    if ((text.size() != 7 && text.size() != 9) || text.front() != '#') {
        return std::nullopt;
    }

    // Red, green, blue, alpha; alpha stays opaque when the text has six digits.
    std::uint8_t bytes[4] = {0, 0, 0, 255};

    // Each pair of hex digits after the '#' is one channel.
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        const char* first = text.data() + 1 + i;

        const auto [end, error] = std::from_chars(first, first + 2, bytes[i / 2], 16);

        // A pair that is not two hex digits makes the whole colour unreadable.
        if (error != std::errc{} || end != first + 2) {
            return std::nullopt;
        }
    }

    return rgba(bytes[0], bytes[1], bytes[2], bytes[3]);
}

// Returns the member of `c` that app.css's `name` (without its dashes) sets, or null for a name
// the menu does not use.
Color* field(Colors& c, std::string_view name) {
    // One app.css name and the member it sets.
    struct Named {
        // The token's name without its leading dashes.
        std::string_view name;
        // The member of Colors it sets.
        Color Colors::* member;
    };

    // Every token the menu reads, by app.css's name.
    static constexpr Named kNames[] = {
        {"ink", &Colors::ink},
        {"ink-deep", &Colors::ink_deep},
        {"panel", &Colors::panel},
        {"panel-hi", &Colors::panel_hi},
        {"brand", &Colors::brand},
        {"bar-top", &Colors::bar_top},
        {"bar-bottom", &Colors::bar_bottom},
        {"bar-stripe", &Colors::bar_stripe},
        {"bar-stripe-alt", &Colors::bar_stripe_alt},
        {"bar-ink", &Colors::bar_label},
        {"bar-ink-deep", &Colors::bar_ink},
        {"amber", &Colors::amber},
        {"gold", &Colors::gold},
        {"text", &Colors::text},
        {"soft", &Colors::soft},
        {"dim", &Colors::dim},
        {"line", &Colors::line},
        {"line-strong", &Colors::line_strong},
        {"err", &Colors::err},
        {"control-card", &Colors::control_card},
        {"control-card-hi", &Colors::control_card_hi},
        {"glow", &Colors::glow},
    };
    const auto* found = std::find_if(std::begin(kNames), std::end(kNames), [&](const Named& n) {
        return n.name == name;
    });

    return found != std::end(kNames) ? &(c.*found->member) : nullptr;
}

// Returns the byte of `c` that starts `shift` bits up: 0 red, 8 green, 16 blue, 24 alpha.
std::uint8_t channel(Color c, int shift) {
    return static_cast<std::uint8_t>(c >> shift & 0xFF);
}

}  // namespace

Colors parse(std::string_view text) {
    Colors c;

    // Each pass takes one comma-separated pair off the front of the text.
    while (!text.empty()) {
        const std::size_t comma = std::min(text.find(','), text.size());
        const std::string_view pair = text.substr(0, comma);

        text.remove_prefix(std::min(comma + 1, text.size()));
        const std::size_t equals = pair.find('=');

        // A pair with no '=' names nothing; skip it.
        if (equals == std::string_view::npos) {
            continue;
        }

        Color* slot = field(c, pair.substr(0, equals));
        const std::optional<Color> value = hex(pair.substr(equals + 1));

        // An unknown name or a bad colour keeps the default.
        if (slot != nullptr && value) {
            *slot = *value;
        }
    }

    return c;
}

const Colors& launcher() {
    static const Colors colors = parse(env::value(env::Var::UiColors).value_or(""));

    return colors;
}

Color mix(Color a, Color b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    // Mixes the one channel at `shift`; called four times below, on the caller's thread.
    const auto at = [&](int shift) {
        const float from = channel(a, shift);
        return static_cast<std::uint8_t>(std::lround(from + (channel(b, shift) - from) * t));
    };

    return rgba(at(0), at(8), at(16), at(24));
}

Color fade(Color c, float t) {
    const float alpha = channel(c, 24) * std::clamp(t, 0.0f, 1.0f);

    // Keeps red, green and blue (the low three bytes) and puts the new alpha in the top one.
    return (c & 0x00FFFFFFu) | static_cast<Color>(std::lround(alpha)) << 24;
}

}  // namespace openrac::ui_colors
