// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The screens' texts in the game's language (mpui/words.h), as C++ strings.

#pragma once

#include <array>
#include <concepts>
#include <string>
#include <string_view>

#include "mpui/words.h"

namespace openrac::mpui::front {

// Returns `english` in the game's language.
inline const char* say(const char* english) {
    return openrac_say(english);
}

// The longest text with its values: a server's description and a message have less.
inline constexpr std::size_t kLongestText = 2048;

// Returns `english` in the game's language with its values in place of "{0}", "{1}" and so on.
template <std::convertible_to<std::string>... Values>
    requires(sizeof...(Values) > 0)
std::string say(const char* english, const Values&... values) {
    const std::array<std::string, sizeof...(Values)> kept{std::string(values)...};
    std::array<const char*, sizeof...(Values) + 1> pointers{};
    std::array<char, kLongestText> out{};

    for (std::size_t n = 0; n < kept.size(); ++n) {
        pointers[n] = kept[n].c_str();
    }

    openrac_say_with(out.data(), out.size(), english, pointers.data());

    return out.data();
}

// Returns `one` or `many` in the game's language, with `count` in place of "{0}".
inline std::string say_count(int count, const char* one, const char* many) {
    std::array<char, 256> out{};
    openrac_say_count(out.data(), out.size(), count, one, many, nullptr);

    return out.data();
}

}  // namespace openrac::mpui::front
