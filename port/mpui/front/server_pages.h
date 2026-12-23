// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A server's own pages in the online menus: its description, what the player has set on the pages
// and has not been sent yet. screens/server.cpp draws a page.

#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "mpui/description.h"
#include "mpui/front/contract.h"

namespace openrac::mpui::front {

// An item of a page. The controls have an Item of their own (ui.h).
using PageItem = openrac::mpui::Item;

// A row of a page as it scrolls: one line of a text, one row of a table, or a control.
struct PageRow {
    const PageItem* item = nullptr;
    int line = 0;      // A text's line; a table's row, -1 for its heading.
    std::string text;  // A text's line.
};

class ServerPages {
public:
    // What the player set on a control.
    struct Value {
        int number = 0;
        std::string text;
    };

    // Takes a description in place of the last. A control it gives a value shows that, unless the
    // player's own is still on its way to the server; one without a value keeps the player's.
    void describe(Description description);
    void forget();

    // Returns page `index`, or null past the last.
    const ScreenSpec* page(int index) const;
    // Returns the index of the page `id`, or -1.
    int find(std::string_view id) const;
    // Returns the pages the screen `place` offers (`online`, `find`, `create`, `lobby`, `staging`,
    // `results`), by index.
    std::vector<int> offered(std::string_view place) const;
    // Whether the server leaves the online menu's command `name` out.
    bool hides(std::string_view name) const;
    // Returns the page the server wants open, or -1. It is told once for each revision.
    int take_shown();

    // Returns the name the value of `item` on `page` is kept under.
    static std::uint64_t value_key(const ScreenSpec& page, const PageItem& item);
    // Returns what `item` shows: what the player set, or what the server said.
    Value value(const ScreenSpec& page, const PageItem& item) const;

    // Sends the server `command` (OPENRAC_FRONT_DO_SERVER): at once, or with `settle` when the
    // player has stopped changing it. One with a key is what its control shows from now on.
    void send(const openrac_front_command& command, bool settle);
    // Sends what waits to settle, when its page closes.
    void settle();
    // Moves on by `seconds` and appends to `out` the commands due, at the pace a server allows.
    void run(float seconds, std::deque<openrac_front_command>& out);

    // The rows of the page drawn last, kept until its width or the description changes.
    struct Layout {
        int page = -1;
        float width = 0.0f;
        std::vector<PageRow> rows;
    };

    Layout layout;

private:
    // Whether the control `key` is still there and the description leaves its value to the player.
    bool keeps(std::uint64_t key) const;

    // A command on its way.
    struct Waiting {
        openrac_front_command command{};
        float wait = 0.0f;  // Seconds until it is due.
    };

    Description m_description;
    std::unordered_map<std::uint64_t, Value> m_values;
    std::deque<Waiting> m_waiting;
    float m_allowance = 4.0f;  // Commands that may go now.
    std::string m_show;        // The page to open next.
    bool m_described = false;
    int m_shown = 0;  // The revision whose page was opened.
};

}  // namespace openrac::mpui::front
