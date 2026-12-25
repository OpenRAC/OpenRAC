// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// SERVERS: every server the hub knows and those the player added, the favourites, the ones played on
// lately and the ones with friends on them, with what the selected one offers. The last row of ALL
// adds a server by its address.

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

constexpr std::array<const char*, 4> kTabs{"servers|ALL", "FAVOURITES", "RECENT", "FRIENDS"};

// The key of the row that adds a server. A server's own key is a digest of its address.
constexpr std::uint64_t kAddKey = 1;
// The longest address is a name of 253 characters; a command carries a little less with its port.
constexpr int kLongestAddress = 250;

// Whether `server` belongs on tab `tab`.
bool on_tab(const openrac_front_server& server, int tab) {
    switch (tab) {
        case 1:
            return (server.flags & OPENRAC_FRONT_SERVER_FAVOURITE) != 0;
        case 2:
            return (server.flags & OPENRAC_FRONT_SERVER_RECENT) != 0;
        case 3:
            return server.friends > 0;
        default:
            return true;
    }
}

// A row of the list: a server, the heading of a group, or the row that adds one.
struct Row {
    const openrac_front_server* server = nullptr;
    const char* heading = nullptr;
};

// The list of tab `tab`: the servers of the hub, then the player's own, each under its heading.
std::vector<Row> rows_of(const openrac_front_state& state, int tab) {
    std::vector<Row> out;

    for (const bool official : {true, false}) {
        const std::size_t before = out.size();
        out.push_back({nullptr, official ? say("OFFICIAL") : say("YOUR SERVERS")});

        for (int n = 0; n < state.server_count; ++n) {
            const openrac_front_server& server = state.servers[n];

            if (on_tab(server, tab)
                && ((server.flags & OPENRAC_FRONT_SERVER_OFFICIAL) != 0) == official) {
                out.push_back({&server, nullptr});
            }
        }

        // ALL ends with the row that adds one.
        if (!official && tab == 0) {
            out.push_back({});
        }

        // A group with nothing in it has no heading.
        if (out.size() == before + 1) {
            out.pop_back();
        }
    }

    return out;
}

// The widths of the list's right columns, the same for the headings and the rows.
struct Columns {
    float games;
    float players;
    float ping;
};

void draw_row(
    Front& front, const ListRow& row, const openrac_front_server& server, const Columns& columns
) {
    Painter& paint = front.paint();
    const bool away =
        (server.flags & (OPENRAC_FRONT_SERVER_AWAY | OPENRAC_FRONT_SERVER_VERSION)) != 0;
    const Colour tone = away ? theme::kDisabled : row.item.focused ? theme::kBright : theme::kGold;
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);

    if ((server.flags & OPENRAC_FRONT_SERVER_AWAY) != 0) {
        paint.text(
            line.cut_right(columns.ping), say("away"), kSmallText, theme::kDisabled, Align::RIGHT
        );
    } else {
        front.ui().ping(line.cut_right(columns.ping), server.ping);
    }

    paint.text(
        line.cut_right(columns.players),
        away ? std::string("-") : of_text(server.players, server.capacity),
        kBodyText,
        server.players > 0 ? tone : theme::kMuted,
        Align::RIGHT
    );

    if (columns.games > 0.0f) {
        line.cut_right(12.0f);
        const std::string offers = (server.flags & OPENRAC_FRONT_SERVER_VERSION) != 0
                                       ? say("Another version")
                                       : server.offers;
        paint.text(
            line.cut_right(columns.games),
            offers,
            kBodyText,
            row.item.focused ? theme::kBright : theme::kMuted
        );
    }

    line.cut_right(8.0f);
    const Area mark = line.cut_left(20.0f);

    // The server the player is on carries a dot; a favourite its star.
    if ((server.flags & OPENRAC_FRONT_SERVER_FAVOURITE) != 0) {
        paint.icon(Icon::STAR, mark, 13.0f, theme::kGold);
    } else if ((server.flags & OPENRAC_FRONT_SERVER_HERE) != 0) {
        paint.dot({mark.middle_x(), mark.middle_y()}, 3.0f, theme::kFriend);
    }

    line.cut_left(4.0f);
    const bool locked = (server.flags & OPENRAC_FRONT_SERVER_LOCKED) != 0;
    Area name = line;
    name.w -= locked ? 18.0f : 0.0f;
    const float wide = paint.text(name, server.name, kBodyText, tone);

    if (locked) {
        paint.icon(Icon::LOCK, {line.x + wide + 5.0f, line.y, 12.0f, line.h}, 12.0f, tone);
    }
}

void draw_add_row(Front& front, const ListRow& row) {
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);

    line.cut_right(8.0f);
    line.cut_left(24.0f);
    front.paint().text(
        line, say("Add a server..."), kBodyText, row.item.focused ? theme::kBright : theme::kMuted
    );
}

// Asks for the address of a server to add.
void ask_address(Front& front) {
    openrac_front_command add{};

    add.kind = OPENRAC_FRONT_DO_ADD_SERVER;
    front.ask(
        say("ADD A SERVER"),
        say("Write the server's address, like play.example.org or play.example.org:7770."),
        add,
        false,
        kLongestAddress
    );
}

// Runs the command on Start: a server the player added is removed, of another the rules are shown.
void run_start(Front& front, const openrac_front_server& server) {
    if ((server.flags & OPENRAC_FRONT_SERVER_OWN) == 0) {
        front.send(OPENRAC_FRONT_DO_SHOW_RULES, 0, 0, server.key);
        return;
    }

    openrac_front_command remove{};

    remove.kind = OPENRAC_FRONT_DO_REMOVE_SERVER;
    remove.key = server.key;
    front.confirm(
        say("REMOVE SERVER"), say("Do you want to take {0} off your list?", server.name), remove
    );
}

// What the selected server is: its own words, then what it has.
void draw_about(Front& front, Area area, const openrac_front_server& server) {
    Painter& paint = front.paint();
    const std::string about = server.about[0] != 0 ? server.about
                              : (server.flags & OPENRAC_FRONT_SERVER_OFFICIAL) != 0
                                  ? say("Official server.")
                                  : say("This server gives no description.");
    paint.wrapped(area.cut_top(area.h - 19.0f), about, kBodyText, theme::kBright, 17.0f);

    const auto fact = [&](Icon icon, const std::string& text, Colour tone = theme::kGold) {
        const float wide = paint.width(text, kSmallText);

        // A fact that no longer fits is left out whole.
        if (area.w < wide + 20.0f) {
            return;
        }

        paint.icon(icon, area.cut_left(14.0f), 12.0f, tone);
        area.cut_left(4.0f);
        paint.text(area.cut_left(wide + 1.0f), text, kSmallText, tone);
        area.cut_left(16.0f);
    };

    if ((server.flags & OPENRAC_FRONT_SERVER_HERE) != 0) {
        fact(Icon::CHECK, say("You are here"), theme::kFriend);
    }
    if (server.friends > 0) {
        fact(
            Icon::FRIEND,
            say_count(server.friends, "{0} friend here", "{0} friends here"),
            theme::kFriend
        );
    }
    if (server.region[0] != 0) {
        fact(Icon::GLOBE, server.region);
    }
    if ((server.flags & OPENRAC_FRONT_SERVER_VOICE) != 0) {
        fact(Icon::MICROPHONE, say("Voice chat"));
    }
    if ((server.flags & OPENRAC_FRONT_SERVER_RANKED) != 0) {
        fact(Icon::TROPHY, say("Ranked"));
    }
    if (server.admins >= 0) {
        fact(Icon::CROWN, say_count(server.admins, "{0} admin online", "{0} admins online"));
    }
    if ((server.flags & OPENRAC_FRONT_SERVER_LOCKED) != 0) {
        fact(Icon::LOCK, say("Password"));
    }
    if (server.games >= 0) {
        fact(Icon::FLAG, say_count(server.games, "{0} open game", "{0} open games"));
    }
}

}  // namespace

void draw_servers(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();

    Area top = cut_tabs(ui, body);
    const std::vector<Row> list = rows_of(state, memory.server_tab);
    const auto servers = static_cast<int>(std::ranges::count_if(list, [](const Row& row) {
        return row.server != nullptr;
    }));

    if (front.wide()) {
        draw_count(front, top, say_count(servers, "{0} server", "{0} servers"));
    }

    std::array<std::string_view, kTabs.size()> labels;
    std::ranges::transform(kTabs, labels.begin(), [](const char* tab) { return say(tab); });
    memory.server_tab = ui.tabs(top, labels, memory.server_tab);

    const Area about = draw_text_box(ui, body.cut_bottom(52.0f));
    body.cut_bottom(theme::kGap);
    const Area table = draw_box(ui, body);
    const Columns columns{
        front.wide() ? 190.0f : 0.0f, front.wide() ? 100.0f : 92.0f, front.wide() ? 72.0f : 62.0f
    };

    // The headings stand over their columns.
    const Area rows = draw_heading(ui, table, "");
    Area head = Area{table.x, table.y, table.w, theme::kRow}.inset(theme::kPad * 0.5f, 0.0f);
    head.cut_right(Ui::bar_width(rows, static_cast<int>(list.size())));
    front.paint()
        .text(head.cut_right(columns.ping), say("PING"), kHeadingText, theme::kGold, Align::RIGHT);
    front.paint().text(
        head.cut_right(columns.players), say("PLAYERS"), kHeadingText, theme::kGold, Align::RIGHT
    );
    if (columns.games > 0.0f) {
        head.cut_right(12.0f);
        front.paint().text(head.cut_right(columns.games), say("GAMES"), kHeadingText, theme::kGold);
    }
    head.cut_left(24.0f);
    front.paint().text(head, say("SERVER"), kHeadingText, theme::kGold);

    ListSpec spec;
    spec.name = "servers";
    spec.count = static_cast<int>(list.size());
    spec.key = [&list](int n) {
        const Row& row = list[static_cast<std::size_t>(n)];
        return row.server != nullptr ? row.server->key : kAddKey;
    };
    spec.heading = [&list](int n) {
        return list[static_cast<std::size_t>(n)].heading != nullptr;
    };
    spec.empty = memory.server_tab == 1   ? say("Mark a server with a star to keep it here")
                 : memory.server_tab == 2 ? say("The servers you play on appear here")
                                          : say("No friend is on another server now");
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        const Row& what = list[static_cast<std::size_t>(row.index)];

        if (what.heading != nullptr) {
            front.paint().text(
                row.area.inset(theme::kPad * 0.5f, 0.0f), what.heading, kSmallText, theme::kMuted
            );
        } else if (what.server != nullptr) {
            draw_row(front, row, *what.server, columns);
        } else {
            draw_add_row(front, row);
        }
    });

    const Row cursor = result.cursor >= 0 && result.cursor < spec.count
                           ? list[static_cast<std::size_t>(result.cursor)]
                           : Row{nullptr, ""};
    const openrac_front_server* selected = cursor.server;
    const bool adds = selected == nullptr && cursor.heading == nullptr;

    if (selected == nullptr) {
        const char* note =
            servers > 0 || memory.server_tab != 0
                ? say("Every OpenRAC server listed here plays with every version of the game.")
            : state.searching != 0 ? say("Looking for servers...")
                                   : say("No server answers. Check your connection");
        front.paint().text(about, note, kSmallText, theme::kMuted);
    } else {
        draw_about(front, about, *selected);
    }

    const bool here = selected != nullptr && (selected->flags & OPENRAC_FRONT_SERVER_HERE) != 0;
    const bool favourite =
        selected != nullptr && (selected->flags & OPENRAC_FRONT_SERVER_FAVOURITE) != 0;

    const bool own = selected != nullptr && (selected->flags & OPENRAC_FRONT_SERVER_OWN) != 0;

    if (result.chosen >= 0 && adds) {
        ask_address(front);
    } else if (result.chosen >= 0 && selected != nullptr) {
        // Choosing the server one is on goes back to its menu.
        if (here) {
            front.back();
        } else {
            front.send(OPENRAC_FRONT_DO_CONNECT, 0, 0, selected->key);
        }
    }
    if (selected != nullptr && ui.take(PRESS_SQUARE)) {
        ui.sound(SOUND_SELECT);
        front.send(OPENRAC_FRONT_DO_FAVOURITE, 0, favourite ? 0 : 1, selected->key);
    }

    if (selected != nullptr && ui.take(PRESS_START)) {
        ui.sound(SOUND_SELECT);
        run_start(front, *selected);
    }

    if (ui.take(PRESS_CIRCLE)) {
        ui.sound(SOUND_SELECT);
        front.send(OPENRAC_FRONT_DO_REFRESH, OPENRAC_FRONT_SERVERS);
    }

    std::vector<Hint> hints{
        {PRESS_ACCEPT, here || adds ? say("SELECT") : say("CONNECT"), selected != nullptr || adds},
        {PRESS_SQUARE, favourite ? say("REMOVE STAR") : say("FAVOURITE"), selected != nullptr},
        {PRESS_START, own ? say("REMOVE") : say("RULES"), selected != nullptr},
        {PRESS_BACK, say("BACK")}
    };

    // The list renews itself, so a narrow picture leaves this one out: three do not fit there.
    if (front.wide()) {
        hints.push_back({PRESS_CIRCLE, say("REFRESH")});
    }

    ui.hints(std::move(hints));
}

}  // namespace openrac::mpui::front
