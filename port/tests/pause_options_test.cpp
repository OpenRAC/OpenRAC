// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which pause menu page is its Options page (game/common/pause_options.h): the page whose state is
// the Options page's, and no other, with the words seen on Novalis (PAL): an item grid page, whose
// focus keeps 0.08 at +0x34, the Options page, and the port's Video page (a copy of Camera's). Then
// the Options page's picture stream, found among its screens, and its entries with Video's; and
// options_menu.h's row_press on ties.

#include <cstdint>
#include <map>
#include <tuple>

#include "check.h"
#include "game/common/options_menu.h"
#include "game/common/pause_options.h"

namespace {

using openrac::frontend::pause_options::entries_with_extra;
using openrac::frontend::pause_options::entries_with_video;
using openrac::frontend::pause_options::options_list;
using openrac::frontend::pause_options::options_stream;

// Returns the game's memory the test lays out: a word by address, 0 where nothing was put.
std::map<std::uint32_t, std::uint32_t>& memory() {
    static std::map<std::uint32_t, std::uint32_t> words;

    return words;
}

// Returns the word at `at`, or 0 when the test put none there; the reader handed to the header.
std::uint32_t read_word(std::uint32_t at) {
    const auto it = memory().find(at);

    return it != memory().end() ? it->second : 0;
}

// Lays out a pause menu page at `at`: its back link at +0x38, its state at +0x3C and its focus at
// +0x40, the fields pause_options.h reads.
void page(std::uint32_t at, std::uint32_t back, std::int32_t state, std::uint32_t focus) {
    memory()[at + 0x38] = back;
    memory()[at + 0x3C] = static_cast<std::uint32_t>(state);
    memory()[at + 0x40] = focus;
}

// A picture stream screen at `screen` with its entries at `entries`, `count` of 7 sectors each
// (a picture's few sectors, pause_options.h), flags 0x20 and a buffer, the only screen of `page`.
void stream_page(std::uint32_t page, std::uint32_t screen, std::uint32_t entries, int count) {
    memory().clear();
    memory()[page + 0x44] = screen;
    memory()[screen + 0x30] = entries;
    memory()[screen + 0x34] = 0x20;
    // 0x3D0000: a buffer in game memory, as Rilgar's.
    memory()[screen + 0x48] = 0x3D0000;

    // Each entry {sector, 7 sectors}, the sectors from 0x1000 on.
    for (int i = 0; i < count; ++i) {
        const std::uint32_t at = entries + 8 * static_cast<std::uint32_t>(i);

        memory()[at] = 0x1000 + static_cast<std::uint32_t>(i);
        memory()[at + 4] = 7;
    }
}

// The stream's entries table must be a word-aligned address from 1 MiB up to below 32 MiB.
void test_the_stream_table_is_in_game_memory() {
    constexpr std::uint32_t kPage = 0x1B50D0;
    constexpr std::uint32_t kScreen = 0x1B5230;

    // 0x100000: 1 MiB, the lowest table taken; 0x1FFFFF8 the highest word below 32 MiB.
    stream_page(kPage, kScreen, 0x100000, 3);
    CHECK(options_stream(read_word, kPage, 0, 3) == kScreen);
    stream_page(kPage, kScreen, 0x1FFFFF8, 1);
    CHECK(options_stream(read_word, kPage, 0, 1) == kScreen);
    // Below 1 MiB, at 32 MiB, and not on a word.
    stream_page(kPage, kScreen, 0xFFFF8, 3);
    CHECK(options_stream(read_word, kPage, 0, 3) == 0);
    stream_page(kPage, kScreen, 0x2000000, 3);
    CHECK(options_stream(read_word, kPage, 0, 3) == 0);
    stream_page(kPage, kScreen, 0x100002, 3);
    CHECK(options_stream(read_word, kPage, 0, 3) == 0);
}

// A screen with no buffer, a flag for another index, or an entry of no sector, no count or more
// than 0x800 sectors is not the stream; the list itself is never taken for it.
void test_a_stream_needs_a_buffer_and_plausible_entries() {
    constexpr std::uint32_t kPage = 0x1B50D0;
    constexpr std::uint32_t kScreen = 0x1B5230;
    constexpr std::uint32_t kEntries = 0x138140;

    stream_page(kPage, kScreen, kEntries, 3);
    memory()[kScreen + 0x48] = 0;
    CHECK(options_stream(read_word, kPage, 0, 3) == 0);

    // Each flag that picks another index (kStreamOtherIndex's bits).
    for (const std::uint32_t flag : {0x1u, 0x2u, 0x4u, 0x8u, 0x100u, 0x400u, 0x1000u}) {
        stream_page(kPage, kScreen, kEntries, 3);
        memory()[kScreen + 0x34] = 0x20 | flag;
        CHECK(options_stream(read_word, kPage, 0, 3) == 0);
    }

    // The second entry: no sector, no count, 0x801 sectors; 0x800 is still a picture's.
    for (const auto& [sector, count, found] :
         {std::tuple{0u, 7u, false},
          std::tuple{0x1001u, 0u, false},
          std::tuple{0x1001u, 0x801u, false},
          std::tuple{0x1001u, 0x800u, true}}) {
        stream_page(kPage, kScreen, kEntries, 3);
        memory()[kEntries + 8] = sector;
        memory()[kEntries + 12] = count;
        CHECK((options_stream(read_word, kPage, 0, 3) == kScreen) == found);
    }

    // The stream's screen given as the list: skipped.
    stream_page(kPage, kScreen, kEntries, 3);
    CHECK(options_stream(read_word, kPage, kScreen, 3) == 0);
}

// Only the page's 14 screen slots (+0x44 to +0x78, MenuPage's screens[14]) are searched: a stream
// in the last slot is found, one at +0x7C, past the array, is not.
void test_the_stream_is_searched_in_the_screen_slots() {
    constexpr std::uint32_t kPage = 0x1B50D0;
    constexpr std::uint32_t kScreen = 0x1B5230;
    constexpr std::uint32_t kEntries = 0x138140;

    stream_page(kPage, kScreen, kEntries, 2);
    memory().erase(kPage + 0x44);
    memory()[kPage + 0x78] = kScreen;
    CHECK(options_stream(read_word, kPage, 0, 2) == kScreen);
    memory().erase(kPage + 0x78);
    memory()[kPage + 0x7C] = kScreen;
    CHECK(options_stream(read_word, kPage, 0, 2) == 0);
}

// A place for the empty entries before 0 or past the count is clamped to the nearer end.
void test_the_empty_entries_place_is_clamped() {
    // Two game entries, {sector, count} each.
    const std::uint32_t game[] = {0x10, 2, 0x20, 3};
    std::uint32_t before[6] = {9, 9, 9, 9, 9, 9};

    entries_with_extra(game, 2, -5, 1, before);
    const std::uint32_t first[] = {0, 0, 0x10, 2, 0x20, 3};

    // The empty entry first, then the game's.
    for (int i = 0; i < 6; ++i) {
        CHECK(before[i] == first[i]);
    }

    std::uint32_t after[6] = {9, 9, 9, 9, 9, 9};

    entries_with_extra(game, 2, 7, 1, after);
    const std::uint32_t last[] = {0x10, 2, 0x20, 3, 0, 0};

    // The game's, then the empty entry.
    for (int i = 0; i < 6; ++i) {
        CHECK(after[i] == last[i]);
    }

    // No game entries: only the empty ones.
    std::uint32_t only[4] = {9, 9, 9, 9};

    entries_with_extra(game, 0, 0, 2, only);
    CHECK(only[0] == 0 && only[1] == 0 && only[2] == 0 && only[3] == 0);
}

// The game's pad bits for Cross, Right and Left (options_menu.h, row_press).
constexpr std::uint32_t kCross = 0x0040;
constexpr std::uint32_t kRight = 0x2000;
constexpr std::uint32_t kLeft = 0x8000;

// Cross only in the stick's word still wins; both d-pad directions give Right, as do both stick
// directions; a stick leaning as far up as sideways gives nothing.
void test_row_press_ties() {
    using openrac::frontend::options_menu::row_press;
    using openrac::frontend::options_menu::RowPress;
    CHECK(row_press(0, kCross, 0.0f, 0.0f) == RowPress::Cross);
    CHECK(row_press(kLeft | kRight, 0, 0.0f, 0.0f) == RowPress::Right);
    CHECK(row_press(0, kLeft | kRight, 1.0f, 0.0f) == RowPress::Right);
    CHECK(row_press(0, kRight, 0.5f, 0.5f) == RowPress::None);
    CHECK(row_press(0, kLeft, -0.5f, -0.5f) == RowPress::None);
    // The d-pad counts however the stick leans: Left with the stick up.
    CHECK(row_press(kLeft, kLeft, 0.0f, -1.0f) == RowPress::Left);
}

// The Options page's list items' picture entries on Rilgar (PAL): HelpDesk, Save, Load, Sound,
// Camera, Subtitles, Quit Game; then the next table's words, which entries[7] read: 446 sectors
// into a picture buffer.
constexpr std::uint32_t kGameEntries[] =
    {0x1359, 7, 0x1360, 7, 0x1367, 7, 0x136E, 6, 0x1374, 7, 0x137B, 8, 0x1383, 6, 0x1389, 0x1BE};

// The pause pages' addresses on Novalis (PAL), as the file comment says; Video is the port's.
constexpr std::uint32_t kRoot = 0x1B2D08;
constexpr std::uint32_t kGrid = 0x1B3538;
constexpr std::uint32_t kOptions = 0x1B50D0;
constexpr std::uint32_t kVideo = 0xE0200210;

// The Options page's screens as on Rilgar (PAL), and the picture entries' table.
constexpr std::uint32_t kHint = 0x1B5368;
constexpr std::uint32_t kStream = 0x1B5230;
constexpr std::uint32_t kList = 0x1B52F8;
constexpr std::uint32_t kOptionsEntries = 0x138140;

// The Options page is the one whose state is the Options page's: not the grid, the root or Video.
void test_the_options_page_is_found_by_its_state() {
    page(kRoot, 0, 2, 0x1B2E38);
    page(kGrid, kRoot, 3, 0x1B36D8);
    memory()[0x1B36D8 + 0x34] = 0x3DA3D70Au;  // the grid's margin, 0.08
    page(kOptions, kRoot, 8, 0x1B5278);
    memory()[0x1B5278 + 0x34] = 0x1B5218u;
    page(kVideo, kOptions, 13, 0xE0200300);

    CHECK(options_list(read_word, kOptions) == 0x1B5278u);
    CHECK(
        options_list(read_word, kGrid) == 0
    );  // pause pages 0 to 3: the crash was reading this focus's list
    CHECK(options_list(read_word, kRoot) == 0);   // the pause menu's own page
    CHECK(options_list(read_word, kVideo) == 0);  // the port's Video page is not the Options page
    CHECK(options_list(read_word, 0) == 0);       // no page
}

// The Options page's picture stream is found among its screens, and a grid's picture is not it.
void test_the_options_stream_is_found_among_its_screens() {
    // The Options page's screens as on Rilgar (PAL): the hint box (+0x30 its flags 0x90), the picture
    // stream (+0x30 its entries, flags 0x20, two buffers) and the list (+0x30 its flags 0x1000).
    memory()[kOptions + 0x44] = kHint;
    memory()[kOptions + 0x48] = kStream;
    memory()[kOptions + 0x4C] = kList;
    memory()[kHint + 0x30] = 0x90;
    memory()[kHint + 0x34] = 0x1B5348;
    memory()[kList + 0x30] = 0x1000;
    memory()[kList + 0x34] = 0x1B5298;
    memory()[kStream + 0x30] = kOptionsEntries;
    memory()[kStream + 0x34] = 0x20;
    memory()[kStream + 0x48] = 0x3D0000;
    memory()[kStream + 0x4C] = 0x3E1800;

    // The game's entries into game memory, word by word.
    for (std::uint32_t i = 0; i < 16; ++i) {
        memory()[kOptionsEntries + 4 * i] = kGameEntries[i];
    }

    CHECK(options_stream(read_word, kOptions, kList, 7) == kStream);
    CHECK(options_stream(read_word, kOptions, kList, 0) == 0);
    CHECK(options_stream(read_word, kGrid, 0x1B36D8, 7) == 0);
    memory()[kStream + 0x34] = 0x24;  // a grid cell's picture: not the list's index
    CHECK(options_stream(read_word, kOptions, kList, 7) == 0);
    memory()[kStream + 0x34] = 0x20;
}

// Video after Sound (the list's fifth item): an empty entry there, Camera's picture at Camera's
// place, and Quit Game's the last of eight, none read past the table.
void test_video_goes_after_sound() {
    std::uint32_t with[16] = {};

    entries_with_video(kGameEntries, 7, 4, with);
    const std::uint32_t want[] =
        {0x1359, 7, 0x1360, 7, 0x1367, 7, 0x136E, 6, 0, 0, 0x1374, 7, 0x137B, 8, 0x1383, 6};

    // Word by word against the table with Video's entry.
    for (int i = 0; i < 16; ++i) {
        CHECK(with[i] == want[i]);
    }

    // The table made from is found no more: its fifth entry has no sectors.
    for (std::uint32_t i = 0; i < 16; ++i) {
        memory()[kOptionsEntries + 4 * i] = with[i];
    }

    CHECK(options_stream(read_word, kOptions, kList, 7) == 0);
    // At the end: after every item.
    std::uint32_t last[16] = {};

    entries_with_video(kGameEntries, 7, 7, last);
    CHECK(last[12] == 0x1383 && last[13] == 6 && last[14] == 0 && last[15] == 0);
}

// Video and the mods' items as several empty entries, and none at the end.
void test_extra_entries_go_after_sound() {
    // Video and two mods' items after Sound: three empty entries there, the rest after them, ten in all.
    std::uint32_t three[20] = {};

    entries_with_extra(kGameEntries, 7, 4, 3, three);
    const std::uint32_t want3[] = {0x1359, 7, 0x1360, 7, 0x1367, 7, 0x136E, 6, 0,      0,
                                   0,      0, 0,      0, 0x1374, 7, 0x137B, 8, 0x1383, 6};

    // Word by word against the table with three empty entries.
    for (int i = 0; i < 20; ++i) {
        CHECK(three[i] == want3[i]);
    }

    // At the end, with no extra: the game's as they are.
    std::uint32_t none[14] = {};

    entries_with_extra(kGameEntries, 7, 7, 0, none);

    // Word by word against the game's own table.
    for (int i = 0; i < 14; ++i) {
        CHECK(none[i] == kGameEntries[i]);
    }
}

}  // namespace

// Runs each case in turn; the first four share the game memory they lay out, in this order.
int main() {
    test_the_options_page_is_found_by_its_state();
    test_the_options_stream_is_found_among_its_screens();
    test_video_goes_after_sound();
    test_extra_entries_go_after_sound();
    test_the_stream_table_is_in_game_memory();
    test_a_stream_needs_a_buffer_and_plausible_entries();
    test_the_stream_is_searched_in_the_screen_slots();
    test_the_empty_entries_place_is_clamped();
    test_row_press_ties();

    return openrac::test::result();
}
