// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "platform/players.h"

#include <algorithm>
#include <utility>

namespace openrac::platform {
namespace {

std::string_view trimmed(std::string_view s) {
    // Drop the spaces a player may put around a name ("keyboard, auto").
    while (!s.empty() && s.front() == ' ') {
        s.remove_prefix(1);
    }

    // And the spaces after it.
    while (!s.empty() && s.back() == ' ') {
        s.remove_suffix(1);
    }

    return s;
}

bool is_controller(std::string_view name) {
    return name != kKeyboard && name != kKeyboardFallback && name != "auto" && name != "none";
}

// Gives each player, in order, the first of their named controllers that is in `connected`
// and not yet `taken`, and marks it taken.
void give_named_controllers(
    const Players& players,
    std::span<const std::string> connected,
    Assignment& out,
    std::vector<bool>& taken
) {
    // Player by player, so an earlier player's claim wins.
    for (int p = 0; p < kPlayers; ++p) {
        // Take the first of this player's named controllers that is connected and still free.
        for (const std::string& name : players.wants[static_cast<std::size_t>(p)]) {
            // "auto" and the keyboard names are not controllers; they are handled after.
            if (!is_controller(name)) {
                continue;
            }

            const auto it = std::find(connected.begin(), connected.end(), name);
            const auto index = static_cast<std::size_t>(it - connected.begin());

            // Connected and not taken by an earlier player: this player's.
            if (it != connected.end() && !taken[index]) {
                out.pad[static_cast<std::size_t>(p)] = static_cast<int>(index);
                taken[index] = true;
                break;
            }
        }
    }
}

// Whether `player` names `name` in their settings.
bool wants(const Players& players, std::size_t player, std::string_view name) {
    const auto& names = players.wants[player];

    return std::find(names.begin(), names.end(), name) != names.end();
}

// Whether `player` says "auto" and has no controller in `now` yet.
bool wants_any(const Players& players, const Assignment& now, std::size_t player) {
    return now.pad[player] < 0 && wants(players, player, "auto");
}

// Gives `player`, if they say "auto" and have no controller yet, the first controller not yet
// `taken`, in connection order, and marks it taken.
void give_auto_controller(
    const Players& players, std::size_t player, Assignment& out, std::vector<bool>& taken
) {
    // A player who already has a controller, or does not say "auto", takes none here.
    if (!wants_any(players, out, player)) {
        return;
    }

    const auto free = std::find(taken.begin(), taken.end(), false);

    // Give the player the first controller left, if any is.
    if (free != taken.end()) {
        *free = true;
        out.pad[player] = static_cast<int>(free - taken.begin());
    }
}

// Whether `index` is a controller of `controllers` that has been pressed; -1 is none.
bool pressed(int index, const Controllers& controllers) {
    return index >= 0 && static_cast<std::size_t>(index) < controllers.pressed;
}

// The first player who names the keyboard as always theirs, -1 for none.
int named_keyboard(const Players& players) {
    // The first player's claim wins.
    for (std::size_t p = 0; p < kPlayers; ++p) {
        // This player names the keyboard; the loop stops at the first.
        if (wants(players, p, kKeyboard)) {
            return static_cast<int>(p);
        }
    }

    return -1;
}

}  // namespace

// ---- Settings ----

Players default_players() {
    Players players;

    players.wants[0] = {"auto", std::string(kKeyboardFallback)};
    players.wants[1] = {"auto"};
    return players;
}

std::string player_key(int player) {
    return "player" + std::to_string(player + 1);
}

std::vector<std::string> read_player(std::string_view value) {
    std::vector<std::string> names;

    // Each comma ends one name; the last name has none after it.
    for (std::size_t at = 0; at <= value.size();) {
        const std::size_t comma = value.find(',', at);
        const std::size_t end = comma == std::string_view::npos ? value.size() : comma;
        const std::string_view name = trimmed(value.substr(at, end - at));

        // Skip empty names, "none", and a name already read.
        if (!name.empty() && name != "none"
            && std::find(names.begin(), names.end(), name) == names.end()) {
            names.emplace_back(name);
        }

        // No comma left: that was the last name.
        if (comma == std::string_view::npos) {
            break;
        }

        at = comma + 1;
    }

    return names;
}

std::string player_value(const std::vector<std::string>& names) {
    std::string out;

    // Join the names with ", ", the form the file writes.
    for (const std::string& name : names) {
        out += out.empty() ? name : ", " + name;
    }

    return out.empty() ? std::string("none") : out;
}

// ---- One player ----

Assignment assign(const Players& players, std::span<const std::string> connected) {
    Assignment out;
    std::vector<bool> taken(connected.size(), false);

    // The keyboard is the first player's that names it.
    out.keyboard = named_keyboard(players);

    // Named controllers first, so a player's own controller is theirs whatever order it came in.
    give_named_controllers(players, connected, out, taken);

    // Then "auto": the first controller left, in connection order.
    for (std::size_t p = 0; p < kPlayers; ++p) {
        give_auto_controller(players, p, out, taken);
    }

    // No one has it always: the first player who has it as a fallback and no controller.
    for (std::size_t p = 0; p < kPlayers && out.keyboard < 0; ++p) {
        // The player has no controller and names the keyboard as a fallback.
        if (out.pad[p] < 0 && wants(players, p, kKeyboardFallback)) {
            out.keyboard = static_cast<int>(p);
        }
    }

    return out;
}

// ---- Two players ----

Seats::Seats(const Assignment& now, const Controllers& controllers) {
    keep(now, controllers);
}

Assignment Seats::assign(const Players& players, const Controllers& controllers) {
    Assignment out;
    std::vector<bool> taken(controllers.ids.size(), false);

    // What the settings name comes first, as in platform::assign().
    out.keyboard = named_keyboard(players);
    give_named_controllers(players, controllers.ids, out, taken);

    // Then "auto" is the controller the player had, wherever it stands among those connected.
    for (std::size_t p = 0; p < kPlayers; ++p) {
        const auto own = std::find(controllers.ids.begin(), controllers.ids.end(), m_seats[p].id);
        const auto index = static_cast<std::size_t>(own - controllers.ids.begin());

        // It is connected, and no player names it.
        if (wants_any(players, out, p) && own != controllers.ids.end() && !taken[index]) {
            out.pad[p] = static_cast<int>(index);
            taken[index] = true;
        }
    }

    // Player 1 has the keyboard or the screen to play on, and player 2 has nothing.
    const bool second_first =
        players == default_players() && out.pad[1] < 0 && (m_keyboard == 0 || m_on_screen);

    // Then the first controller left, to the one with nothing before the other.
    give_auto_controller(players, second_first ? 1 : 0, out, taken);
    give_auto_controller(players, second_first ? 0 : 1, out, taken);

    // No one has the keyboard always.
    if (out.keyboard < 0) {
        out.keyboard = fallback_keyboard(players, out, controllers);
    }

    keep(out, controllers);

    return out;
}

bool Seats::keeps(std::string_view id) const {
    return std::ranges::any_of(m_seats, [id](const Seat& seat) {
        return seat.sure && seat.id == id;
    });
}

void Seats::give_way() {
    // The first player's place is looked at first.
    for (Seat& seat : m_seats) {
        // Nobody has pressed the controller that holds it.
        if (!seat.sure && !seat.id.empty()) {
            seat = Seat{};
            return;
        }
    }
}

bool Seats::play_on_screen(const Players& players, const Assignment& now) {
    // The screen is all player 1 has.
    if (now.pad[0] < 0) {
        m_on_screen = true;
        return false;
    }

    // Player 2 has a device nobody has pressed, and player 1's is no better.
    const bool no_better = now.pad[1] >= 0 && !m_seats[0].sure;

    // Player 2 has a controller, or one that may come back; or the settings say who has which.
    if (no_better || m_seats[1].sure || !(players == default_players())) {
        return false;
    }

    m_on_screen = true;
    m_seats[1] = std::exchange(m_seats[0], Seat{});

    return true;
}

bool Seats::play_on_keyboard(const Players& players, const Assignment& now) {
    // There is no controller to give, player 2 has one, or the settings say who has which.
    if (now.pad[0] < 0 || now.pad[1] >= 0 || !(players == default_players())) {
        return false;
    }

    m_keyboard = 0;
    m_seats[1] = std::exchange(m_seats[0], Seat{});

    return true;
}

int Seats::fallback_keyboard(
    const Players& players, const Assignment& now, const Controllers& controllers
) const {
    const bool defaults = players == default_players();

    // Whether the keyboard may be `p`'s: their settings say so and they have no controller, or with
    // the default settings, player 2 has none that was pressed.
    const auto may_have = [&](std::size_t p) {
        return (now.pad[p] < 0 && wants(players, p, kKeyboardFallback))
               || (defaults && p == 1 && !pressed(now.pad[p], controllers));
    };

    // The player who has it keeps it: the other's controller leaving does not take it away.
    if (m_keyboard >= 0 && may_have(static_cast<std::size_t>(m_keyboard))) {
        return m_keyboard;
    }

    // Otherwise the first player who may have it.
    for (std::size_t p = 0; p < kPlayers; ++p) {
        // This player may; the loop stops at the first.
        if (may_have(p)) {
            return static_cast<int>(p);
        }
    }

    return -1;
}

void Seats::keep(const Assignment& now, const Controllers& controllers) {
    m_keyboard = now.keyboard;

    // A player with no controller now keeps the place of the one that left.
    for (std::size_t p = 0; p < kPlayers; ++p) {
        const int index = now.pad[p];
        Seat& seat = m_seats[p];
        const bool sure = pressed(index, controllers);

        // A controller that was pressed takes the place; another only one nobody is sure of.
        if (index >= 0 && (sure || !seat.sure)) {
            seat = {controllers.ids[static_cast<std::size_t>(index)], sure};
        }
    }
}

// ---- Controllers' ids ----

std::string returning_id(
    std::string_view model,
    std::string_view path,
    std::span<const SeenController> seen,
    std::span<const std::string> taken
) {
    // Without a place to know it by, a controller is a new one.
    if (path.empty() || path.starts_with("/dev/") || path.starts_with("XInput#")) {
        return {};
    }

    // The controllers seen, at most one a path and model.
    for (const SeenController& s : seen) {
        // The same model in the same place, and no other controller has its id now.
        if (s.path == path && s.model == model
            && std::find(taken.begin(), taken.end(), s.id) == taken.end()) {
            return s.id;
        }
    }

    return {};
}

std::string controller_id(
    std::string_view guid, std::string_view serial, std::span<const std::string> taken
) {
    std::string base(guid);

    // The serial, where SDL has one, tells two of one model apart.
    if (!serial.empty()) {
        base += "-";
        base += serial;
    }

    // The plain id is free: use it.
    if (std::find(taken.begin(), taken.end(), base) == taken.end()) {
        return base;
    }

    // Another of the same model and no serial to tell them apart: the next number free.
    for (int n = 2;; ++n) {
        std::string id = base + "#" + std::to_string(n);

        // Stop at the first number no connected controller has.
        if (std::find(taken.begin(), taken.end(), id) == taken.end()) {
            return id;
        }
    }
}

}  // namespace openrac::platform
