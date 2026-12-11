// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' play queries (openrac_mod.h, interface 1.40): the gameplay decisions a mod takes over,
// one mod per kind, and the asking of them. mods.cpp holds the one table and asks it.

#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

#include "openrac/openrac_mod.h"

namespace openrac::mods {
// The table of play queries: each kind of decision belongs to at most one mod.
//
// Registrations own no game state. Removal restores the game's default decisions. Only the game's
// thread uses it.
class PlayQueries {
    // One mod's registration.
    struct Entry {
        // The mod that added it; it goes when the mod unloads.
        openrac_mod* owner;
        // The OPENRAC_PLAY_QUERY_ bits it answers.
        uint32_t kinds;
        // The mod's answer function.
        openrac_play_query_fn fn;
        // Passed back to `fn` as it was given.
        void* user;
        // True once `fn` threw; it is not asked again.
        bool disabled = false;
    };

    // The registrations, in the order they were added.
    std::vector<Entry> m_entries;
    // True while a mod's function runs, so a query it makes gets the game's own value.
    bool m_dispatching = false;

    // Asks `entry`'s function for its decision on `query`, a copy of the question. Returns its
    // value, or `original` when the function threw.
    int32_t answer(Entry& entry, openrac_play_query query, int32_t original) {
        m_dispatching = true;

        // A mod that throws loses its kinds for good and the game keeps its own value.
        try {
            entry.fn(entry.user, &query);
        } catch (...) {
            entry.disabled = true;
            query.value = original;
        }

        m_dispatching = false;

        return query.value;
    }

    // Returns whether `value` is in range for `kind`: 0 or 1 for a yes-or-no kind, not negative for
    // a revisit's bolt or experience reward, anything for the others.
    [[nodiscard]] static bool in_range(uint32_t kind, int32_t value) {
        const uint32_t booleans = OPENRAC_PLAY_QUERY_CHALLENGE_AVAILABLE
                                  | OPENRAC_PLAY_QUERY_ITEM_RESPAWN | OPENRAC_PLAY_QUERY_MENU_ACTION
                                  | OPENRAC_PLAY_QUERY_HERO_OVERRIDE;

        // A yes-or-no kind answered with anything but 0 or 1 is out of range.
        if ((kind & booleans) && value != 0 && value != 1) {
            return false;
        }

        // A negative bolt or experience reward on a revisit is out of range.
        return !(
            (kind & (OPENRAC_PLAY_QUERY_REVISIT_BOLTS | OPENRAC_PLAY_QUERY_REVISIT_XP)) && value < 0
        );
    }

public:
    // Gives `owner` the kinds in `kinds` (OPENRAC_PLAY_QUERY_ bits), answered by `fn` with `user`.
    // Returns OPENRAC_HOOK_OK, OPENRAC_HOOK_TAKEN when another registration has one of the kinds,
    // or OPENRAC_HOOK_UNKNOWN for no owner, no function, or no kind or an unknown bit.
    int add(openrac_mod* owner, uint32_t kinds, openrac_play_query_fn fn, void* user) {
        // A kind outside OPENRAC_PLAY_QUERY_ALL is one this port does not ask.
        if (!owner || !fn || !kinds || (kinds & ~OPENRAC_PLAY_QUERY_ALL)) {
            return OPENRAC_HOOK_UNKNOWN;
        }

        // Each kind belongs to one mod only.
        for (const auto& entry : m_entries) {
            // A kind already taken refuses the whole request.
            if (entry.kinds & kinds) {
                return OPENRAC_HOOK_TAKEN;
            }
        }

        m_entries.push_back({owner, kinds, fn, user});

        return OPENRAC_HOOK_OK;
    }

    // Drops every registration of `owner`; its kinds go back to the game's own decisions.
    void remove(openrac_mod* owner) {
        std::erase_if(m_entries, [owner](const Entry& entry) { return entry.owner == owner; });
    }

    // Asks the mod that owns `kind` (one OPENRAC_PLAY_QUERY_ bit) for its decision. Returns its
    // value, or `original` when no mod owns the kind, a query is already running, the mod's
    // function threw, or its value is out of range for the kind.
    // NOLINTNEXTLINE(readability-function-size): its six values are the fields of the ABI's openrac_play_query
    int32_t query(
        uint32_t kind,
        int32_t level,
        uint32_t subject,
        int32_t index,
        int32_t original,
        int32_t alternate
    ) {
        // A query from inside a mod's answer, or a `kind` that is not one single bit, gets the
        // game's value.
        if (m_dispatching || !kind || (kind & (kind - 1))) {
            return original;
        }

        // The first registration that owns the kind answers.
        for (auto& entry : m_entries) {
            // A registration for other kinds, or one whose function threw before, is passed over.
            if (!(entry.kinds & kind) || entry.disabled) {
                continue;
            }

            const openrac_play_query query{
                sizeof query, kind, level, subject, index, original, alternate, original
            };

            const int32_t value = answer(entry, query, original);

            return in_range(kind, value) ? value : original;
        }

        return original;
    }
};
}  // namespace openrac::mods
