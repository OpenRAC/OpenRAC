// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One line of UTF-8 text being typed: its caret, its selection, and the editing keys on them.
// Positions are bytes and always stand between whole characters.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace openrac::mpui::front {

// Returns how many characters `text` holds.
std::size_t count_characters(std::string_view text);

// Works on `text` in place; the caret and the anchor are the caller's to keep between frames.
struct TextEdit {
    std::string& text;
    std::size_t caret = 0;   // Where the next character goes.
    std::size_t anchor = 0;  // The selection's other end; the caret for none.
    int most = 0;            // The most characters the text may hold.

    // Brings both positions back into the text and onto a character's start.
    void clamp();

    // Applies the EditKey bits `edits`; `extend` keeps the anchor, so that a move selects.
    void apply(std::uint32_t edits, bool extend);

    // Puts `added` in place of the selection, without control characters and as much as fits.
    void insert(std::string_view added);

private:
    // Removes the selection. Returns false when there is none.
    bool erase_selection();
};

}  // namespace openrac::mpui::front
