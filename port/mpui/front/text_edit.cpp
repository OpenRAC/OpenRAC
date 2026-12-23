// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/text_edit.h"

#include <algorithm>

#include "mpui/front/input.h"

namespace openrac::mpui::front {
namespace {

// Returns whether the byte `c` continues a character rather than starting one.
bool continues(char c) {
    return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
}

// Returns the start of the character before `at`, or 0.
std::size_t before(std::string_view text, std::size_t at) {
    while (at > 0 && continues(text[--at])) {
    }

    return at;
}

// Returns the start of the character after the one at `at`, or the text's end.
std::size_t after(std::string_view text, std::size_t at) {
    if (at < text.size()) {
        ++at;
    }
    while (at < text.size() && continues(text[at])) {
        ++at;
    }

    return at;
}

}  // namespace

std::size_t count_characters(std::string_view text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return !continues(c);
    }));
}

void TextEdit::clamp() {
    caret = std::min(caret, text.size());
    anchor = std::min(anchor, text.size());

    while (caret > 0 && caret < text.size() && continues(text[caret])) {
        --caret;
    }
    while (anchor > 0 && anchor < text.size() && continues(text[anchor])) {
        --anchor;
    }
}

bool TextEdit::erase_selection() {
    if (caret == anchor) {
        return false;
    }

    const std::size_t first = std::min(caret, anchor);
    text.erase(first, std::max(caret, anchor) - first);
    caret = anchor = first;

    return true;
}

void TextEdit::apply(std::uint32_t edits, bool extend) {
    const bool selecting = caret != anchor;

    if ((edits & EDIT_ALL) != 0) {
        anchor = 0;
        caret = text.size();
        return;
    }

    // Left and right first leave a selection, at its end that way.
    if ((edits & EDIT_LEFT) != 0) {
        caret = selecting && !extend ? std::min(caret, anchor) : before(text, caret);
    }
    if ((edits & EDIT_RIGHT) != 0) {
        caret = selecting && !extend ? std::max(caret, anchor) : after(text, caret);
    }
    if ((edits & EDIT_HOME) != 0) {
        caret = 0;
    }
    if ((edits & EDIT_END) != 0) {
        caret = text.size();
    }
    if ((edits & (EDIT_LEFT | EDIT_RIGHT | EDIT_HOME | EDIT_END)) != 0 && !extend) {
        anchor = caret;
    }

    if ((edits & (EDIT_BACKSPACE | EDIT_DELETE | EDIT_CUT)) != 0 && !erase_selection()) {
        if ((edits & EDIT_BACKSPACE) != 0) {
            anchor = before(text, caret);
        } else if ((edits & EDIT_DELETE) != 0) {
            anchor = after(text, caret);
        }

        erase_selection();
    }
}

void TextEdit::insert(std::string_view added) {
    if (added.empty()) {
        return;
    }

    erase_selection();
    std::size_t held = count_characters(text);

    // Each character goes in whole, or not at all.
    for (std::size_t at = 0; at < added.size();) {
        const std::size_t end = after(added, at);
        const std::string_view character = added.substr(at, end - at);
        const auto lead = static_cast<unsigned char>(character[0]);
        at = end;

        // Control characters never go into a line of text.
        if (lead < 0x20u || lead == 0x7Fu || held >= static_cast<std::size_t>(most)) {
            continue;
        }

        text.insert(caret, character);
        caret += character.size();
        ++held;
    }

    anchor = caret;
}

}  // namespace openrac::mpui::front
