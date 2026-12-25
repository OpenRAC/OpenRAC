// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The table behind mpui/words.h, for the words themselves and their test.

#pragma once

#include <span>

namespace openrac::mpui {

// One text in every language the games come in.
struct Words {
    const char* english;  // The key, with its place before a bar when it has one (openrac_say).
    const char* french;
    const char* german;
    const char* spanish;
    const char* italian;
};

// Returns every text, in no order.
std::span<const Words> words_table();

}  // namespace openrac::mpui
