// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The on-screen pad's action buttons (touch_pad.h, Arc style) as data. The game names its
// situation, a context ("foot", "menu"; game_host.h, openrac_game_touch), and the sets read here
// say which buttons it shows: an icon, the pad buttons it holds and a size. The pad only presses
// buttons, as a DualShock 2 would.
//
// Sets are JSON (port/game/common/touch/sets/*.json, a mod's "touch" file; docs/port/MODS.md):
//
//   { "contexts": { "foot": { "extends": "base", "actions": [
//       { "id": "jump", "icon": "jump", "press": ["cross"], "size": "large" },
//       { "id": "swing", "icon": "swing", "press": ["circle"], "when": "swing_target" } ] } } }
//
// Actions are listed most used first; the pad fills its places in that order. A set read later adds
// to one read before: same id replaces, "replace": true clears the context first. MODS.md lists
// the fields.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::platform {

// How big an action's button is drawn, the set's "size".
enum class TouchSize : std::uint8_t {
    Large,
    Medium,
    Small
};

// Where on the screen an action's button goes, the set's "side".
enum class TouchSide : std::uint8_t {
    Arc,   // around the right thumb
    Left,  // above the stick, for the left thumb
    Top,   // along the top edge, beside the options button
    Hint   // where the eye is, for a "when" one (its default)
};

// One action button of a context, as a set lists it.
struct TouchAction {
    std::string id;                      // the name a later set or an "instead" refers to it by
    std::string icon;                    // the picture drawn on the button
    std::uint16_t press = 0;             // the pad's buttons (pad.h's Button bits) held while it is
    std::uint16_t then = 0;              // added kThenDelayMs after the press
    TouchSize size = TouchSize::Medium;  // how big it is drawn
    TouchSide side = TouchSide::Arc;     // where it goes
    int at =
        -1;  // its own place (arc 0 to 7, left 0 to 2), the same in every context; -1: next free
    std::string when;     // a hint that must be up for it to show; empty: always
    std::string instead;  // with `when`: the action whose place (and size) it takes meanwhile
    bool toggle = false;  // a tap turns it on and the next off, instead of holding
    bool wide = false;    // a pill wider than high, for a wide icon
    bool stick = false;   // while held, the finger's slide pushes the left stick

    bool operator==(const TouchAction&) const = default;
};

// The action sets read so far, by context name. A plain value: copied and moved as a whole.
class TouchActionSets {
public:
    // Reads a set (the JSON above) over those read before. False with `error` set when the text is
    // not such a set; the sets read before stay as they were.
    bool read(std::string_view json, std::string_view source, std::string& error);

    // The actions of `context`, its "extends" chain first; empty for an unknown name.
    [[nodiscard]] std::vector<TouchAction> actions(std::string_view context) const;

    // Whether `context` (or one it extends) shows the d-pad in the stick's place.
    [[nodiscard]] bool dpad(std::string_view context) const;

    // Whether any set read so far names `context`.
    [[nodiscard]] bool has(std::string_view context) const { return m_contexts.contains(context); }

    // Forgets every set read so far.
    void clear() { m_contexts.clear(); }

private:
    // One context as the sets give it, before its "extends" chain is followed.
    struct Context {
        std::string extends;               // the context it builds on; empty for none
        std::vector<TouchAction> actions;  // its own actions, in the set's order
        bool dpad = false;                 // shows the d-pad in the stick's place
    };

    // Puts the contexts of a set `read` whole over those read before: a new context, or one the
    // set marks in `replace`, is taken as given; any other adds its actions and its d-pad to the
    // old one's, and its base if it names one. Moves from `read`.
    void lay_over(
        std::map<std::string, Context, std::less<>>& read,
        std::map<std::string, bool, std::less<>>& replace
    );

    // `context` and the contexts it extends, nearest first.
    [[nodiscard]] std::vector<const Context*> chain(std::string_view context) const;

    // Every context read so far, by name.
    std::map<std::string, Context, std::less<>> m_contexts;
};

// The pad's buttons by name ("cross", "r1", "up", "start"...), 0 for an unknown name.
std::uint16_t touch_button_bits(std::string_view name);

}  // namespace openrac::platform
