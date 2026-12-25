// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the multiplayer's texts (mpui/words.h): that each has all five languages with the same
// values and letters the game's fonts draw, and how values, counts and capitals are written.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "mpui/words.h"
#include "mpui/words_table.h"
#include "tests/check.h"

namespace {

using openrac::mpui::Words;

// The console's language numbers.
enum Language : int {
    kEnglish = 1,
    kFrench = 2,
    kSpanish = 3,
    kGerman = 4,
    kItalian = 5,
};

// Returns the "{n}" marks of `text`, sorted.
std::vector<char> marks(std::string_view text) {
    std::vector<char> out;

    for (std::size_t at = 0; at + 2 < text.size(); ++at) {
        // A mark is one digit between braces.
        if (text[at] == '{' && text[at + 2] == '}') {
            out.push_back(text[at + 1]);
        }
    }

    std::ranges::sort(out);

    return out;
}

// Returns whether the game's fonts have every character of `text`: ASCII, the accented letters
// Unicode has below 0x100, and the French joined oe.
bool drawable(std::string_view text) {
    for (std::size_t at = 0; at < text.size(); ++at) {
        const auto lead = static_cast<unsigned char>(text[at]);

        if (lead >= 0x20 && lead < 0x7F) {
            continue;
        }

        const auto next =
            at + 1 < text.size() ? static_cast<unsigned char>(text[at + 1]) : std::uint8_t{0};
        const bool latin = (lead == 0xC2 && next >= 0xA1) || lead == 0xC3;
        const bool joined = lead == 0xC5 && (next == 0x92 || next == 0x93);

        // Any other character would leave a gap on the screen.
        if (!latin && !joined) {
            return false;
        }

        ++at;
    }

    return true;
}

// Returns whether `text` keeps the spaces `key` starts and ends with: other texts join it there.
bool same_ends(std::string_view key, std::string_view text) {
    const std::size_t bar = key.find('|');
    const std::string_view english = bar == key.npos ? key : key.substr(bar + 1);

    return !text.empty() && (english.front() == ' ') == (text.front() == ' ')
           && (english.back() == ' ') == (text.back() == ' ');
}

// Every text has all its languages, whole.
void test_the_table_is_complete() {
    std::set<std::string_view> keys;

    for (const Words& row : openrac::mpui::words_table()) {
        CHECK(keys.insert(row.english).second);

        for (const char* const text : {row.french, row.german, row.spanish, row.italian}) {
            const bool good =
                marks(text) == marks(row.english) && drawable(text) && same_ends(row.english, text);
            CHECK(good);

            // Names the text, for the one who has to mend it.
            if (!good) {
                std::fprintf(stderr, "  \"%s\": \"%s\"\n", row.english, text);
            }
        }
    }
}

// Each number of the console's picks its language, and any other is English.
void test_the_languages() {
    const std::string_view key = "maps|Any";
    openrac_say_in(kEnglish);
    CHECK(openrac_say("Players") == std::string_view("Players"));
    CHECK(openrac_say(key.data()) == std::string_view("Any"));
    openrac_say_in(kFrench);
    CHECK(openrac_say("Players") == std::string_view("Joueurs"));
    openrac_say_in(kSpanish);
    CHECK(openrac_say("Players") == std::string_view("Jugadores"));
    openrac_say_in(kGerman);
    CHECK(openrac_say("Players") == std::string_view("Spieler"));
    openrac_say_in(kItalian);
    CHECK(openrac_say("Players") == std::string_view("Giocatori"));
    // A name nobody translates.
    CHECK(openrac_say("Nova") == std::string_view("Nova"));
    openrac_say_in(0);
    CHECK(openrac_say("Players") == std::string_view("Players"));
}

// Values stand where the language wants them, and a text too long never ends in half a letter.
void test_values() {
    std::array<char, 64> out{};
    const std::array<const char*, 2> name{"Nova", nullptr};
    openrac_say_in(kEnglish);
    openrac_say_with(out.data(), out.size(), "{0}'s game", name.data());
    CHECK(out.data() == std::string_view("Nova's game"));
    openrac_say_in(kFrench);
    openrac_say_with(out.data(), out.size(), "{0}'s game", name.data());
    CHECK(out.data() == std::string_view("Partie de Nova"));

    // "é" has two bytes, and three fit with the end.
    std::array<char, 4> small{};
    openrac_say_with(small.data(), small.size(), "aa\xC3\xA9", nullptr);
    CHECK(small.data() == std::string_view("aa"));
}

// One and many, where the French count 0 as one.
void test_counts() {
    std::array<char, 64> out{};
    const auto say = [&out](int count) {
        openrac_say_count(
            out.data(), out.size(), count, "{0} minute ago", "{0} minutes ago", nullptr
        );

        return std::string_view(out.data());
    };

    openrac_say_in(kEnglish);
    CHECK(say(0) == "0 minutes ago");
    CHECK(say(1) == "1 minute ago");
    openrac_say_in(kFrench);
    CHECK(say(0) == "Il y a 0 minute");
    CHECK(say(2) == "Il y a 2 minutes");
}

// The capitals of the five languages' letters, each in the bytes it had.
void test_capitals() {
    std::string text = "n\xC5\x93uds \xC3\xA9t\xC3\xA9 stra\xC3\x9F"
                       "e \xC2\xBF \xC3\xB7 9";
    openrac_to_capitals(text.data());
    CHECK(text == "N\xC5\x92UDS \xC3\x89T\xC3\x89 STRASSE \xC2\xBF \xC3\xB7 9");
}

}  // namespace

int main() {
    test_the_table_is_complete();
    test_the_languages();
    test_values();
    test_counts();
    test_capitals();

    return openrac::test::result();
}
