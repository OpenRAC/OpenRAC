// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "platform/players.h"

#include <algorithm>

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

// Gives each player who says "auto" and has no controller yet the first controller not yet
// `taken`, in connection order, and marks it taken.
void give_auto_controllers(const Players& players, Assignment& out, std::vector<bool>& taken) {
    // Player by player, so an earlier player gets the earlier controller.
    for (int p = 0; p < kPlayers; ++p) {
        const auto& wants = players.wants[static_cast<std::size_t>(p)];

        // A player who already has a controller, or does not say "auto", takes none here.
        if (out.pad[static_cast<std::size_t>(p)] >= 0
            || std::find(wants.begin(), wants.end(), "auto") == wants.end()) {
            continue;
        }

        const auto free = std::find(taken.begin(), taken.end(), false);

        // Give the player the first controller left, if any is.
        if (free != taken.end()) {
            *free = true;
            out.pad[static_cast<std::size_t>(p)] = static_cast<int>(free - taken.begin());
        }
    }
}

}  // namespace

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

Assignment assign(const Players& players, std::span<const std::string> connected) {
    Assignment out;
    std::vector<bool> taken(connected.size(), false);

    // The keyboard is the first player's that names it.
    for (int p = 0; p < kPlayers && out.keyboard < 0; ++p) {
        const auto& wants = players.wants[static_cast<std::size_t>(p)];

        // This player names the keyboard; the loop stops at the first.
        if (std::find(wants.begin(), wants.end(), kKeyboard) != wants.end()) {
            out.keyboard = p;
        }
    }

    // Named controllers first, so a player's own controller is theirs whatever order it came in.
    give_named_controllers(players, connected, out, taken);

    // Then "auto": the first controller left, in connection order.
    give_auto_controllers(players, out, taken);

    // No one has it always: the first player who has it as a fallback and no controller.
    for (int p = 0; p < kPlayers && out.keyboard < 0; ++p) {
        const auto& wants = players.wants[static_cast<std::size_t>(p)];

        // The player has no controller and names the keyboard as a fallback.
        if (out.pad[static_cast<std::size_t>(p)] < 0
            && std::find(wants.begin(), wants.end(), kKeyboardFallback) != wants.end()) {
            out.keyboard = p;
        }
    }

    return out;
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
