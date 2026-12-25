// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Small parts more than one online screen draws: a player's icons, names and rows, chat lines, and
// the popups' panel.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "mpui/front/front.h"
#include "mpui/front/words.h"

namespace openrac::mpui::front {

inline constexpr TextStyle kHeadingText{Font::WIDE, theme::kHeading};
// A name someone gave, at the head of a box. The wide letters are for the menus' own capitals.
inline constexpr TextStyle kNameText{Font::PLAIN, 16.5f};
inline constexpr TextStyle kBodyText{Font::PLAIN, theme::kBody};
inline constexpr TextStyle kSmallText{Font::PLAIN, theme::kSmall};

// Returns whether `person` has the flag bits `flags`.
inline bool has(const openrac_front_person& person, std::uint32_t flags) {
    return (person.flags & flags) != 0;
}

// The colour of a player's name: green for the player and their friends, grey for one who is away
// or blocked.
Colour name_colour(std::uint32_t flags, bool focused);

// The icons of a player's platform and device.
Icon platform_icon(int platform);
Icon input_icon(int input);
// "Phone, touch", "Windows, Xbox pad".
std::string describe_card(const openrac_front_person& person);

// Draws both icons in `area` from the left, or the one of a hidden card.
void draw_card_icons(Front& front, const Area& area, const openrac_front_person& person, bool lit);

// Prints a player's name and, where there is room, the tag that tells two players of one name
// apart.
void draw_name(Front& front, const Area& area, const openrac_front_person& person, Colour colour);

// The mark before a name: talking, host, admin, friend. Icon::NONE for none.
Icon person_mark(const openrac_front_person& person, Colour& colour);

// Draws the team's mark: its colour and its own shape, so the teams differ without the colour too.
void draw_team(Front& front, Point centre, int team, float size);
// "BLUE", from the state's names.
std::string_view team_name(const openrac_front_state& state, int team);

// Prints `text` on one line. One too long for `area` slides to its end and back.
void draw_sliding(
    Front& front, const Area& area, std::string_view text, TextStyle style, Colour colour
);

// Returns `text` in capitals, as the menus' titles are.
std::string capitals(std::string text);

// Copies `text` into a field of `size` bytes, cut between whole characters.
void copy_text(char* out, std::size_t size, std::string_view text);

// "12", "4/8".
std::string count_text(int count);
std::string of_text(int count, int most);
// "20 min", "No limit".
std::string minutes_text(int minutes);

// Draws the chat's lines, the newest at the bottom, with the wheel and a finger scrolling back.
void draw_chat_lines(Front& front, const Area& box, std::string_view name);
// Draws the line to write in, its counter and its send button. Sends what is written.
void draw_chat_entry(Front& front, const Area& area, std::string_view name);

// What a list of the game's options did this frame.
struct OptionsResult {
    const openrac_front_option* selected = nullptr;
    int command = -1;  // The command chosen, an index of `commands`.
};

// Draws the options of `page` as one scrolling list with `commands` under them. A change is sent as
// `step`, a text as `text`.
OptionsResult draw_options(
    Front& front,
    const Area& area,
    std::string_view name,
    const openrac_front_option* options,
    int count,
    int page,
    std::span<const char* const> commands,
    int step,
    int text
);

// Starts a popup `width` by `height` in the middle of the picture, with `title` on a line of its
// own when it has one. Returns the area inside. Ends with Ui::end_layer().
Area begin_popup(
    Front& front, std::string_view name, float width, float height, std::string_view title = {}
);

// Starts a message box `width` wide with room for `height` between its margins. Its text and answers
// stay off the edges, as in the game's own boxes. Ends with Ui::end_layer().
Area begin_message(
    Front& front, std::string_view name, float width, float height, std::string_view title = {}
);

// Returns how wide a text is in a message box `width` wide.
float message_width(float width);

// Returns where answer `n` of `count` is on `row`: all of one width, in the middle.
Area answer_area(const Area& row, int count, int n);

// Prints `text` with `icon` before it, both in the middle of `area`.
void draw_message_head(
    Front& front, const Area& area, Icon icon, std::string_view text, TextStyle style, Colour colour
);

// Draws the light that runs along the top of `area` while something goes on.
void draw_wait(Front& front, const Area& area);

// Draws the box for a screen's tabs along the top of `body` and takes it, with the gap under it, off
// `body`. Returns the area inside.
Area cut_tabs(Ui& ui, Area& body);

// Prints how many a list holds at the right end of the tabs' box and takes it off `tabs`.
void draw_count(Front& front, Area& tabs, std::string_view text);

// Draws "`first`, `second`" as the next text of `box`, on up to four lines `pitch` apart when one
// has no room, and takes the lines off `box`.
void draw_pair(
    Front& front,
    Area& box,
    const std::string& first,
    const std::string& second,
    TextStyle style,
    Colour colour,
    float pitch
);

// Returns where a player is ("Bakisi Isles, Siege"), or only its first part when `width` has no room
// for all of it.
std::string place_text(Front& front, std::string_view where, float width);

// Draws the photo of the state's map in a frame, its name and the mode over a shade at its foot.
void draw_map_photo(Front& front, const Area& area, std::string_view map, std::string_view mode);

// Draws a picture with a thin edge.
void draw_framed_picture(Front& front, const Area& area, int picture);

}  // namespace openrac::mpui::front
