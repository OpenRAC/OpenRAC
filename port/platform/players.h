// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Which controller is which player: the game's two pad ports, and what reads into each.
//
// Each player names what it reads from, in the global controls file (docs/port/CONTROLS.md):
//
//   player1 = auto, keyboard-fallback
//   player2 = auto
//
// "auto" is the first controller no other player has; a controller's id one controller, whichever
// order it was connected in; "keyboard" the keyboard, always; "keyboard-fallback" the keyboard
// while the player has no controller; "none" nothing. (The on-screen pad is always player 1's.) A
// player may name several controllers, the first one connected counting, and "auto" after them as
// a fallback. The defaults: the first controller is player 1, the second player 2, and the
// keyboard is player 1's only while no controller is theirs.
//
// A controller's id is SDL's GUID for its model, and its serial number where SDL reports one,
// so it is the same from one run to the next; two of one model without serials are told apart
// by the order they were connected in ("<guid>#2"). SDL's instance numbers, new each time a
// controller connects, are never kept.
//
// While two players share the screen (Input::set_local_players), Seats takes assign()'s place: each
// keeps what they play with, however long it lies idle and whoever else comes or goes.

#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::platform {

inline constexpr int kPlayers = 2;  // the game's pad ports, input.h's kPadPorts

// The keyboard, always; and the keyboard while the player has no controller.
inline constexpr std::string_view kKeyboard = "keyboard";
inline constexpr std::string_view kKeyboardFallback = "keyboard-fallback";

// What each player reads from, as the file says it: "auto", ids, "keyboard", "keyboard-fallback" or
// "none".
struct Players {
    // Each player's names, in the order the file gives them.
    std::array<std::vector<std::string>, kPlayers> wants;

    // The same names for every player.
    bool operator==(const Players&) const = default;
};

// The defaults: player 1 the first controller (the keyboard while there is none), player 2 the
// next.
Players default_players();

// The settings key of a player, "player1" or "player2".
std::string player_key(int player);

// One player's value as the file writes it ("keyboard, auto"), read into names; empty or "none"
// reads as nothing.
std::vector<std::string> read_player(std::string_view value);

// The names as the file writes them, "none" for nothing.
std::string player_value(const std::vector<std::string>& names);

// Which controller, by its place in `connected` (the controllers' ids, in the order they were
// connected), each player reads, -1 for none; and which player has the keyboard, -1 none.
struct Assignment {
    std::array<int, kPlayers> pad{-1, -1};  // each player's controller, -1 for none
    int keyboard = -1;                      // the player with the keyboard, -1 for none

    // The same controllers and keyboard for every player.
    bool operator==(const Assignment&) const = default;
};

// Assigns the controllers: first the players that name a connected controller's id get it, then
// the players that say "auto" take the first ones left, in the players' order.
Assignment assign(const Players& players, std::span<const std::string> connected);

// The controllers connected now, as Seats takes them: those pressed so far first, one that came
// back to its place among them (Seats::keeps()), then the others, each in the order they came.
struct Controllers {
    std::span<const std::string> ids;  // each controller's id
    std::size_t pressed = 0;           // how many of them, from the first, have been pressed
};

// Who plays with what while two players share the screen.
//
// assign() works out each player from the controllers there are, so one that leaves moves the next
// player up. Seats remembers: "auto" is then the controller the player had, or a free one while
// that is gone. One that nobody has pressed holds a place only until another is pressed (a dock's
// or a keyboard's device that SDL lists as a gamepad).
//
// With the default settings the keyboard is also player 2's, while they have no controller that
// was pressed; and a new controller goes first to a player 2 who has none when player 1 plays on
// the keyboard or the touch screen.
class Seats {
public:
    // Nobody has a place yet.
    Seats() = default;
    // Each player's place is what `now` gives them of `controllers`.
    Seats(const Assignment& now, const Controllers& controllers);

    // What each player reads now, from their settings and their places, which it brings up to date.
    // A controller or a keyboard a player names comes before any place.
    Assignment assign(const Players& players, const Controllers& controllers);

    // Whether controller `id` has a place of its own: a player pressed it, and it has not been
    // replaced since.
    [[nodiscard]] bool keeps(std::string_view id) const;

    // Frees the first place held by a controller nobody has pressed, for one that was just pressed
    // and is no player's; the next assign() gives it away.
    void give_way();

    // Player 1 plays on the touch screen, `now` being what each reads: with the default settings
    // their controller is player 2's from the next assign() on, unless player 2 has or had one
    // that was pressed. Returns whether it moved.
    bool play_on_screen(const Players& players, const Assignment& now);

    // Player 1 plays on the keyboard as the second joins, `now` being what each reads: with the
    // default settings the only controller is then player 2's from the next assign() on. Returns
    // whether it moved.
    bool play_on_keyboard(const Players& players, const Assignment& now);

private:
    // A player's place.
    struct Seat {
        std::string id;     // The controller's id, empty for none.
        bool sure = false;  // It was pressed, so it stays the player's while it is gone.
    };

    // The player the keyboard falls back to, `now` giving the controllers; -1 for none.
    [[nodiscard]] int fallback_keyboard(
        const Players& players, const Assignment& now, const Controllers& controllers
    ) const;
    // Notes what each player reads now. A controller nobody has pressed does not take the place of
    // one that was.
    void keep(const Assignment& now, const Controllers& controllers);

    std::array<Seat, kPlayers> m_seats;  // each player's place
    int m_keyboard = -1;                 // the player who had the keyboard last, -1 for none
    bool m_on_screen = false;            // player 1 plays on the touch screen, not a controller
};

// A controller seen since the program started, and where it was plugged in.
struct SeenController {
    std::string model;  // its GUID, with its serial number where SDL has one
    std::string path;   // SDL's path of the device (the system's own name for its place)
    std::string id;     // the id it had
};

// The id a controller of `model` at `path` had before it left, from `seen`: two of one model that
// both leave get their own ids back in any order, where the system names the place each is plugged
// in. Empty when it is new, the id is one of `taken`, or the path is empty or a number the system
// gives the next one to come (Linux's /dev, Windows' XInput).
std::string returning_id(
    std::string_view model,
    std::string_view path,
    std::span<const SeenController> seen,
    std::span<const std::string> taken
);

// The id of a controller of model `guid` (SDL's GUID as text) with serial number `serial` (empty
// when SDL has none), not one of `taken` (the connected controllers' ids).
std::string controller_id(
    std::string_view guid, std::string_view serial, std::span<const std::string> taken
);

}  // namespace openrac::platform
