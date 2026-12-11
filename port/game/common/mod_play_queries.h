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
    std::vector<Entry> entries_;
    // True while a mod's function runs, so a query it makes gets the game's own value.
    bool dispatching_ = false;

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
        for (const auto& entry : entries_) {
            // A kind already taken refuses the whole request.
            if (entry.kinds & kinds) {
                return OPENRAC_HOOK_TAKEN;
            }
        }

        entries_.push_back({owner, kinds, fn, user});

        return OPENRAC_HOOK_OK;
    }

    // Drops every registration of `owner`; its kinds go back to the game's own decisions.
    void remove(openrac_mod* owner) {
        std::erase_if(entries_, [owner](const Entry& entry) { return entry.owner == owner; });
    }

    // Asks the mod that owns `kind` (one OPENRAC_PLAY_QUERY_ bit) for its decision. Returns its
    // value, or `original` when no mod owns the kind, a query is already running, the mod's
    // function threw, or its value is out of range for the kind.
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
        if (dispatching_ || !kind || (kind & (kind - 1))) {
            return original;
        }

        // The first registration that owns the kind answers.
        for (auto& entry : entries_) {
            // A registration for other kinds, or one whose function threw before, is passed over.
            if (!(entry.kinds & kind) || entry.disabled) {
                continue;
            }

            openrac_play_query query{
                sizeof query, kind, level, subject, index, original, alternate, original
            };
            dispatching_ = true;

            // A mod that throws loses its kinds for good and the game keeps its own value.
            try {
                entry.fn(entry.user, &query);
            } catch (...) {
                entry.disabled = true;
                query.value = original;
            }

            dispatching_ = false;
            const uint32_t booleans =
                OPENRAC_PLAY_QUERY_CHALLENGE_AVAILABLE | OPENRAC_PLAY_QUERY_ITEM_RESPAWN
                | OPENRAC_PLAY_QUERY_MENU_ACTION | OPENRAC_PLAY_QUERY_HERO_OVERRIDE;

            // A yes-or-no kind answered with anything but 0 or 1 is ignored.
            if ((kind & booleans) && query.value != 0 && query.value != 1) {
                return original;
            }

            // A negative bolt or experience reward on a revisit is ignored.
            if ((kind & (OPENRAC_PLAY_QUERY_REVISIT_BOLTS | OPENRAC_PLAY_QUERY_REVISIT_XP))
                && query.value < 0) {
                return original;
            }

            return query.value;
        }

        return original;
    }
};
}  // namespace openrac::mods
