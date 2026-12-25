// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A server's own pages: server_pages.h.

#include "mpui/front/server_pages.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>

#include "mpui/front/ui.h"
#include "mpui/front/words.h"

namespace openrac::mpui::front {
namespace {

// A server answers five actions at once and then one a second (its UI_BURST and UI_PER_SECOND) and
// drops the others. One is kept back for the action of a notice.
constexpr float kBurst = 4.0f;
constexpr float kPerSecond = 1.0f;
// How long a value has to stand still before it is sent.
constexpr float kSettle = 0.6f;
constexpr std::size_t kMostWaiting = 16;

// The screens a description of schema 1 or 2 lays out, and what they are called here.
struct Bound {
    std::string_view id, place;
};

constexpr Bound kBound[] = {
    {"game_list", "find"},
    {"staging", "staging"},
    {"scoreboard", "results"},
};

// Turns the buttons and texts an older description adds to the game's own screens into pages those
// screens offer. Their tables are the menus' own.
void offer_bound_screens(Description& description) {
    for (const Bound& bound : kBound) {
        const auto at = std::find_if(
            description.screens.begin(), description.screens.end(), [&bound](const auto& screen) {
                return screen.id == bound.id;
            }
        );

        if (at == description.screens.end()) {
            continue;
        }

        std::erase_if(at->items, [](const PageItem& item) {
            return item.kind == ItemKind::TABLE
                   || (item.kind == ItemKind::TEXT && !item.key.empty());
        });

        if (at->items.empty()) {
            description.screens.erase(at);
            continue;
        }

        at->on = {std::string(bound.place)};

        if (at->title.empty()) {
            at->title = say("SERVER");
        }
    }
}

}  // namespace

void ServerPages::describe(Description description) {
    offer_bound_screens(description);

    if (!description.show.empty() && (!m_described || description.revision != m_shown)) {
        m_show = description.show;
        m_shown = description.revision;
    } else if (description.screen(m_show) == nullptr) {
        m_show.clear();
    }

    m_described = true;
    m_description = std::move(description);
    layout = {};

    std::erase_if(m_values, [this](const auto& each) {
        const bool waits =
            std::any_of(m_waiting.begin(), m_waiting.end(), [&each](const Waiting& waiting) {
                return waiting.command.key == each.first;
            });
        return !waits && !keeps(each.first);
    });
}

bool ServerPages::keeps(std::uint64_t key) const {
    for (const ScreenSpec& page : m_description.screens) {
        for (const PageItem& item : page.items) {
            if (!item.key.empty() && value_key(page, item) == key) {
                return !item.given;
            }
        }
    }

    return false;
}

void ServerPages::forget() {
    *this = {};
}

const ScreenSpec* ServerPages::page(int index) const {
    return index >= 0 && index < std::ssize(m_description.screens)
               ? &m_description.screens[static_cast<std::size_t>(index)]
               : nullptr;
}

int ServerPages::find(std::string_view id) const {
    const ScreenSpec* found = m_description.screen(id);

    return found != nullptr ? static_cast<int>(found - m_description.screens.data()) : -1;
}

std::vector<int> ServerPages::offered(std::string_view place) const {
    std::vector<int> out;

    for (int n = 0; const ScreenSpec& page : m_description.screens) {
        if (std::find(page.on.begin(), page.on.end(), place) != page.on.end()) {
            out.push_back(n);
        }

        ++n;
    }

    return out;
}

bool ServerPages::hides(std::string_view name) const {
    const auto& hide = m_description.hide;

    return std::find(hide.begin(), hide.end(), name) != hide.end();
}

int ServerPages::take_shown() {
    return find(std::exchange(m_show, {}));
}

std::uint64_t ServerPages::value_key(const ScreenSpec& page, const PageItem& item) {
    return std::uint64_t{make_id(page.id)} << 32 | make_id(item.key);
}

ServerPages::Value ServerPages::value(const ScreenSpec& page, const PageItem& item) const {
    const auto set = m_values.find(value_key(page, item));

    if (set == m_values.end()) {
        return {item.value, item.text};
    }

    // The range may be another one since the player set it.
    Value value = set->second;

    if (item.kind == ItemKind::NUMBER) {
        value.number = std::clamp(value.number, item.low, item.high);
    } else if (item.kind == ItemKind::CHOICE) {
        value.number = std::clamp(value.number, 0, static_cast<int>(item.choices.size()) - 1);
    }

    return value;
}

void ServerPages::send(const openrac_front_command& command, bool settle) {
    if (command.key != 0) {
        m_values[command.key] = {command.value, command.text};
        // Only the last value counts.
        std::erase_if(m_waiting, [&command](const Waiting& waiting) {
            return waiting.command.key == command.key;
        });
    }

    // What was set before this goes before it.
    if (!settle) {
        this->settle();
    }
    if (m_waiting.size() < kMostWaiting) {
        m_waiting.push_back({command, settle ? kSettle : 0.0f});
    }
}

void ServerPages::settle() {
    for (Waiting& waiting : m_waiting) {
        waiting.wait = 0.0f;
    }
}

void ServerPages::run(float seconds, std::deque<openrac_front_command>& out) {
    m_allowance = std::min(m_allowance + seconds * kPerSecond, kBurst);

    for (Waiting& waiting : m_waiting) {
        waiting.wait -= seconds;
    }

    // They go in order, so that a button never overtakes the choice made before it.
    while (!m_waiting.empty() && m_waiting.front().wait <= 0.0f && m_allowance >= 1.0f) {
        out.push_back(m_waiting.front().command);
        m_waiting.pop_front();
        m_allowance -= 1.0f;
    }
}

}  // namespace openrac::mpui::front
