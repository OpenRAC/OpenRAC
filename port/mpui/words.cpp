// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Finds a text's translation (mpui/words.h) and fills in its values.

#include "mpui/words.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>
#include <unordered_map>

#include "mpui/words_table.h"

namespace openrac::mpui {
namespace {

// The console's language numbers that have a column of their own.
enum Language : int {
    kEnglish = 1,
    kFrench = 2,
    kSpanish = 3,
    kGerman = 4,
    kItalian = 5,
};

// The language set. Atomic: the game's thread writes it, any thread that has a text to show reads.
constinit std::atomic<int> g_language{kEnglish};

// Returns the rows by their English key, built on first use.
const std::unordered_map<std::string_view, const Words*>& rows() {
    static const auto kRows = [] {
        std::unordered_map<std::string_view, const Words*> out;
        out.reserve(words_table().size());

        for (const Words& row : words_table()) {
            out.emplace(row.english, &row);
        }

        return out;
    }();

    return kRows;
}

// Returns the row of `english`, null for a name or a text of a server's own, and when there is no
// memory for the index: the text then stays English.
const Words* find(std::string_view english) noexcept {
    try {
        const auto found = rows().find(english);

        return found != rows().end() ? found->second : nullptr;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

// Returns the English text of a key: what follows the bar when the key names its place.
const char* text_of(const char* key) {
    const char* const bar = std::strchr(key, '|');

    return bar != nullptr ? bar + 1 : key;
}

// Writes text to a field of the caller's, cut between whole characters where the field ends.
class Field {
public:
    Field(char* out, std::size_t size) : m_out(out), m_size(size) {
        // A field of no bytes has no room for the end either.
        if (m_size != 0) {
            m_out[0] = 0;
        }
    }

    // Adds as much of `text` as fits.
    void add(std::string_view text) {
        // What follows a cut text would stand in the wrong place.
        if (m_full || m_size == 0) {
            return;
        }

        const std::size_t room = m_size - 1 - m_used;
        std::size_t length = std::min(text.size(), room);

        m_full = text.size() > room;

        // Never half a character: its later bytes have 10 in their top bits.
        while (m_full && length > 0
               && (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u) {
            --length;
        }

        std::memcpy(m_out + m_used, text.data(), length);
        m_used += length;
        m_out[m_used] = 0;
    }

private:
    char* m_out;
    std::size_t m_size;
    std::size_t m_used = 0;
    bool m_full = false;
};

// Writes `text` to `out` with each "{n}" replaced by `values[n]`. One past the last value stays.
void fill(Field out, std::string_view text, const char* const* values, std::size_t count) {
    std::size_t start = 0;

    for (std::size_t at = 0; at + 2 < text.size(); ++at) {
        const bool mark =
            text[at] == '{' && text[at + 2] == '}' && text[at + 1] >= '0' && text[at + 1] <= '9';
        const std::size_t value = mark ? static_cast<std::size_t>(text[at + 1] - '0') : count;

        // The text so far, then the value; the search goes on past the closing brace.
        if (value < count) {
            out.add(text.substr(start, at - start));
            out.add(values[value]);
            start = at + 3;
            at += 2;
        }
    }

    out.add(text.substr(start));
}

// Returns how many values `values` has before its null.
std::size_t count_values(const char* const* values) {
    std::size_t count = 0;

    while (values != nullptr && values[count] != nullptr) {
        ++count;
    }

    return count;
}

}  // namespace
}  // namespace openrac::mpui

void openrac_say_in(int language) {
    openrac::mpui::g_language.store(language, std::memory_order_relaxed);
}

const char* openrac_say(const char* english) {
    using namespace openrac::mpui;
    const Words* const found = find(english);

    if (found == nullptr) {
        return english;
    }

    const Words& row = *found;

    switch (g_language.load(std::memory_order_relaxed)) {
        case kFrench:
            return row.french;
        case kSpanish:
            return row.spanish;
        case kGerman:
            return row.german;
        case kItalian:
            return row.italian;
        default:
            return text_of(row.english);
    }
}

void openrac_say_with(char* out, size_t size, const char* english, const char* const* values) {
    using namespace openrac::mpui;
    fill({out, size}, openrac_say(english), values, count_values(values));
}

void openrac_say_count(
    char* out, size_t size, int count, const char* one, const char* many, const char* const* values
) {
    using namespace openrac::mpui;
    const bool french = g_language.load(std::memory_order_relaxed) == kFrench;
    const bool single = count == 1 || (french && count == 0);
    std::array<char, 16> number{};

    std::snprintf(number.data(), number.size(), "%d", count);
    // The count, and the most values a text has beside it.
    std::array<const char*, 10> all{number.data()};
    const std::size_t more = std::min(count_values(values), all.size() - 1);

    if (more > 0) {
        std::copy_n(values, more, all.begin() + 1);
    }

    fill({out, size}, openrac_say(single ? one : many), all.data(), more + 1);
}

void openrac_to_capitals(char* text) {
    // A letter's second byte is read with its first, so a cut one at the end is left alone.
    for (char* at = text; *at != 0; ++at) {
        const auto lead = static_cast<unsigned char>(at[0]);
        const auto next = static_cast<unsigned char>(at[1]);

        if (lead >= 'a' && lead <= 'z') {
            *at = static_cast<char>(lead - 'a' + 'A');
        } else if (lead == 0xC3 && next == 0x9F) {
            // The sharp s (U+00DF).
            at[0] = 'S';
            at[1] = 'S';
            ++at;
        } else if (lead == 0xC3 && next >= 0xA0 && next <= 0xBE && next != 0xB7) {
            // U+00E0 to U+00FE, each 0x20 after its capital, but for the division sign (U+00F7).
            at[1] = static_cast<char>(next - 0x20);
            ++at;
        } else if (lead == 0xC5 && next == 0x93) {
            // The joined oe (U+0153), next to its capital.
            at[1] = static_cast<char>(0x92);
            ++at;
        }
    }
}
