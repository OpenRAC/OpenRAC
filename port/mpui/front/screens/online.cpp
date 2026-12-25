// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// ONLINE PLAY: the menu, what its selected command does, the player's own card, the friends who are
// online and an invitation.

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// A command of the menu.
struct Command {
    const char* label;
    int screen;             // The screen it opens, CLOSED for one that does something else.
    std::string_view name;  // What a server leaves it out by.
};

constexpr std::array<Command, 9> kCommands{{
    {"QUICK MATCH", OPENRAC_FRONT_CLOSED, "quick_match"},
    {"FIND GAME", OPENRAC_FRONT_FIND, "find"},
    {"CREATE GAME", OPENRAC_FRONT_CREATE, "create"},
    {"LOBBY", OPENRAC_FRONT_LOBBY, "lobby"},
    {"FRIENDS", OPENRAC_FRONT_FRIENDS, "friends"},
    {"CLAN", OPENRAC_FRONT_CLAN, "clan"},
    {"STATS", OPENRAC_FRONT_STATS, "stats"},
    {"SERVERS", OPENRAC_FRONT_SERVERS, "servers"},
    {"SETTINGS", OPENRAC_FRONT_SETTINGS, "settings"},
}};

// The server's own pages stand before this command.
constexpr std::string_view kAfterPages = "servers";
// What the menu leaves of its column for the help under it.
constexpr float kHelpRoom = 88.0f;

// What the help box says about the command under the selection.
std::string help_text(const openrac_front_state& state, int command) {
    const openrac_front_link& link = state.link;

    switch (command) {
        case 0:
            return state.quick_search != 0
                       ? say("Looking for a game that suits you. Choose it again to stop.")
                       : say("Join a game right away. Quick Match picks the best open game for "
                             "you, or starts one when there is none.");
        case 1: {
            const int open = std::max(link.games, state.game_count);

            if (open <= 0) {
                return say(
                    "Browse the open games and join one. No game is open now: create the first."
                );
            }

            return std::string(say("Browse the open games and join one.")) + ' '
                   + say_count(open, "{0} game is open", "{0} games are open")
                   + (link.friend_games > 0
                          ? say(", {0} of them with friends.", std::to_string(link.friend_games))
                          : std::string("."));
        }
        case 2:
            return say("Set up a game your way: map, mode, weapons and who may join.");
        case 3:
            return std::string(say("Chat and talk with everyone on this server."))
                   + (link.players > 0
                          ? ' '
                                + say_count(
                                    link.players, "{0} player is here.", "{0} players are here."
                                )
                          : std::string());
        case 4:
            return say("See where your friends are, follow them into a game, and answer requests.");
        case 5:
            return state.clan_name[0] != 0
                       ? say("{0}: members, invitations and the clan's message.", state.clan_name)
                       : std::string(say("Start a clan, or join one with an invitation."));
        case 6:
            return say("Your record in every mode, and the ranking.");
        case 7:
            return say("Choose another server. You are on {0}.", link.server);
        default:
            return say("Voice, chat, privacy and how games on this computer are shared.");
    }
}

// The command that opens a page of the server's, in the menu's own capitals.
void draw_page_command(Front& front, const Area& row, Id id, int page) {
    Ui& ui = front.ui();
    const Item it = ui.item(id, row);
    front.paint().text(
        row,
        capitals(front.pages().page(page)->title),
        kHeadingText,
        it.focused ? theme::kBright : theme::kGold,
        Align::CENTRE
    );
    front.paint().rule(row);

    if (it.chosen) {
        front.open_page(page);
    }
}

// The player's own card: name, devices, rank, wins and clan.
void draw_me(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    const openrac_front_person& me = state.me;
    Ui& ui = front.ui();
    const Item card = ui.item(make_id("my card"), area);
    Area inside = draw_text_box(ui, area);
    Area top = inside.cut_top(inside.h * 0.5f);
    draw_card_icons(front, top.cut_right(36.0f), me, card.focused);
    front.paint().text(top, me.name, kNameText, theme::kBright);

    std::string facts =
        me.rank > 0 ? say("Rank {0}", std::to_string(me.rank)) : say("Not ranked yet");

    if ((me.flags & OPENRAC_FRONT_GUEST) != 0) {
        facts = say("Guest, not ranked");
    } else if (me.wins >= 0) {
        facts += "    " + say("Wins {0}", std::to_string(me.wins));
    }
    if (me.clan[0] != 0) {
        facts += "    " + say("Clan {0}", me.clan);
    }

    front.paint().text(inside, facts, kSmallText, theme::kGold);

    if (card.chosen || ui.take(PRESS_SQUARE)) {
        front.show_person(me);
    }
}

// A friend's row: name, where they are, their devices and their ping.
void draw_friend(Front& front, const ListRow& row, const openrac_front_person& person) {
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
    const bool playing = has(person, OPENRAC_FRONT_JOINABLE);

    if (front.wide()) {
        front.ui().ping(line.cut_right(42.0f), person.ping);
        line.cut_right(8.0f);
    }

    draw_card_icons(front, line.cut_right(36.0f), person, row.item.focused);
    line.cut_right(6.0f);
    front.paint().text(
        line.cut_left(line.w * 0.4f),
        person.name,
        kBodyText,
        name_colour(person.flags, row.item.focused)
    );
    line.cut_left(6.0f);
    front.paint().text(
        line,
        place_text(front, person.where, line.w),
        kBodyText,
        playing ? theme::kGold : theme::kMuted
    );
}

// The strip at the bottom: an invitation, or the server's message, or how busy it is.
void draw_strip(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    const openrac_front_invitation& invitation = state.invitation;
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const Item strip = ui.item(make_id("online strip"), area);
    Area line = draw_text_box(ui, area);

    if (front.invited()) {
        const float pulse = 0.75f + 0.25f * static_cast<float>(std::sin(ui.time() * 4.0));
        const float wide = paint.width(say("JOIN"), kHeadingText);
        const float cue = ui.prompt_width(15.0f, PRESS_R1);
        paint.text(
            line.cut_right(wide + 1.0f),
            say("JOIN"),
            kHeadingText,
            strip.focused ? theme::kBright : theme::kGold
        );
        line.cut_right(5.0f);
        const Area place = line.cut_right(cue);
        ui.prompt({place.x, place.middle_y() - 7.5f}, 15.0f, PRESS_R1);
        line.cut_right(6.0f);
        paint.icon(Icon::FRIEND_ADD, line.cut_left(16.0f), 14.0f, theme::kFriend.faded(pulse));
        line.cut_left(5.0f);
        draw_sliding(
            front,
            line,
            say("{0} invites you: {1}", invitation.from, invitation.text),
            kBodyText,
            theme::kBright
        );

        if (ui.take(PRESS_R1)) {
            front.answer_invitation(true);
        } else if (strip.chosen) {
            front.show(Popup::INVITATION);
        }

        return;
    }

    if (state.motd[0] != 0) {
        paint.icon(Icon::INFO, line.cut_left(16.0f), 13.0f, theme::kGold);
        line.cut_left(5.0f);
        std::string first = state.motd;

        for (char& c : first) {
            c = c == '\n' ? ' ' : c;
        }

        draw_sliding(front, line, first, kSmallText, strip.focused ? theme::kBright : theme::kGold);

        // The whole message opens in a box of its own.
        if (strip.chosen) {
            front.confirm(say("MESSAGE OF THE DAY"), state.motd, {});
            front.memory().prompt_note =
                say("No server needs your recovery words. Type them only in the launcher.");
        }

        return;
    }

    paint.icon(Icon::GLOBE, line.cut_left(16.0f), 13.0f, theme::kMuted);
    line.cut_left(5.0f);
    const int players = std::max(state.link.players, 0);
    const int games = std::max(state.link.games, 0);
    paint.text(
        line,
        say("{0} online, {1}",
            say_count(players, "{0} player", "{0} players"),
            say_count(games, "{0} open game", "{0} open games")),
        kSmallText,
        strip.focused ? theme::kBright : theme::kMuted
    );

    if (strip.chosen) {
        front.open(OPENRAC_FRONT_LOBBY);
    }
}

// The open games, shown under a short list of friends so the space tells something.
void draw_open_games(Front& front, const Area& area) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    const Area rows =
        draw_heading(ui, draw_box(ui, area), say("OPEN GAMES"), count_text(state.game_count));
    ListSpec spec;
    spec.name = "online games";
    spec.count = state.game_count;
    spec.key = [&state](int n) {
        return state.games[n].key;
    };
    spec.empty = state.searching != 0 ? say("Looking for games...")
                                      : say("No game is open. Create the first!");
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        const openrac_front_game& game = state.games[row.index];
        Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
        const Colour tone = row.item.focused ? theme::kBright : theme::kGold;
        front.paint().text(
            line.cut_right(34.0f), of_text(game.players, game.most), kBodyText, tone, Align::RIGHT
        );
        line.cut_right(6.0f);
        front.paint().text(line.cut_left(line.w * 0.44f), game.name, kBodyText, tone);
        line.cut_left(6.0f);
        front.paint().text(
            line,
            place_text(front, std::string(game.map_name) + ", " + game.mode_name, line.w),
            kBodyText,
            theme::kMuted
        );
    });

    if (result.chosen >= 0) {
        front.memory().game = state.games[result.chosen].key;
        front.open(OPENRAC_FRONT_FIND);
    }
}

}  // namespace

void draw_online(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    Area left = body.cut_left(front.wide() ? 236.0f : 200.0f);
    body.cut_left(theme::kGap);

    // ---- The menu ----

    const std::vector<int> pages = front.pages().offered("online");
    const auto left_out = [&front](const Command& command) {
        return front.pages().hides(command.name);
    };
    const auto count = static_cast<int>(
        kCommands.size() + pages.size()
        - static_cast<std::size_t>(std::count_if(kCommands.begin(), kCommands.end(), left_out))
    );
    const float menu_high = std::min(CommandBox::height(count), left.h - kHelpRoom - theme::kGap);
    CommandBox menu(ui, left.cut_top(menu_high), count);
    left.cut_top(theme::kGap);
    Memory& memory = front.memory();
    bool first = true;

    for (std::size_t n = 0; n < kCommands.size(); ++n) {
        const Command& command = kCommands[n];

        if (command.name == kAfterPages) {
            for (const int page : pages) {
                const ScreenSpec& spec = *front.pages().page(page);
                const Id id = make_id("server page", make_id(spec.id));
                draw_page_command(front, menu.row(), id, page);

                if (ui.focused(id)) {
                    memory.command_page = spec.id;
                }
            }
        }
        if (left_out(command)) {
            continue;
        }

        const bool searching = n == 0 && state.quick_search != 0;
        const std::string_view label = say(searching ? "STOP SEARCHING" : command.label);
        const Area row = menu.row();
        const Id id = make_id(label);

        // The first there is: a server may leave out the ones before it.
        if (std::exchange(first, false)) {
            ui.focus_first(id);
        }
        if (ui.command(row, label)) {
            if (command.screen != OPENRAC_FRONT_CLOSED) {
                front.open(command.screen);
            } else {
                front.send(searching ? OPENRAC_FRONT_DO_CANCEL : OPENRAC_FRONT_DO_QUICK_MATCH);
            }
        }
        if (ui.focused(id)) {
            memory.command = static_cast<int>(n);
            memory.command_page.clear();
        }

        // Requests that wait are counted beside FRIENDS.
        if (command.screen == OPENRAC_FRONT_FRIENDS) {
            const auto waits = std::count_if(
                state.friends, state.friends + state.friend_count, [](const auto& person) {
                    return has(person, OPENRAC_FRONT_REQUESTED);
                }
            );

            if (waits > 0) {
                ui.chip({row.right() - 30.0f, row.y + 3.5f}, std::to_string(waits), theme::kFriend);
            }
        }
    }

    Area help = draw_text_box(ui, left);
    Area server = help.cut_bottom(20.0f);
    paint.fill({server.x, server.y - theme::kRule * 0.5f, server.w, theme::kRule}, theme::kLine);
    paint.dot(
        {server.x + 6.0f, server.middle_y()},
        3.0f,
        state.link.ping >= 0 ? theme::kFriend : theme::kWarning
    );
    ui.ping(server.cut_right(42.0f), state.link.ping);
    server.cut_left(15.0f);
    paint.text(server, state.link.server, kSmallText, theme::kGold);

    const ScreenSpec* page = front.pages().page(front.pages().find(memory.command_page));
    paint.wrapped(
        help,
        page == nullptr      ? help_text(state, memory.command)
        : page->help.empty() ? say("A page of {0}.", state.link.server)
                             : page->help,
        kBodyText,
        theme::kGold,
        front.wide() ? 18.0f : 17.0f
    );

    // ---- The player, their friends, the strip ----

    draw_me(front, body.cut_top(50.0f));
    body.cut_top(theme::kGap);
    draw_strip(front, body.cut_bottom(33.0f));
    body.cut_bottom(theme::kGap);

    // The friends who are online come first in the list the game gives.
    const auto online = static_cast<int>(
        std::count_if(state.friends, state.friends + state.friend_count, [](const auto& person) {
            return has(person, OPENRAC_FRONT_ONLINE_NOW);
        })
    );

    // A short list of friends leaves room for the open games.
    if (online < 5) {
        const float rows = static_cast<float>(std::max(online, 2)) * theme::kRow;
        draw_open_games(front, body.cut_bottom(body.h - rows - theme::kRow - 12.0f - theme::kGap));
        body.cut_bottom(theme::kGap);
    }

    const Area rows = draw_heading(
        ui,
        draw_box(ui, body),
        say("FRIENDS ONLINE"),
        state.social != 0
            ? say("{0} of {1}", std::to_string(online), std::to_string(state.friend_count))
            : std::string()
    );
    ListSpec spec;
    spec.name = "friends online";
    spec.count = online;
    spec.key = [&state](int n) {
        return state.friends[n].key;
    };
    spec.empty = state.social == 0         ? say("Sign in with the launcher to see your friends")
                 : state.friend_count == 0 ? say("Add friends from the lobby or after a game")
                                           : say("No friend is online now");
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        draw_friend(front, row, state.friends[row.index]);
    });

    if (result.chosen >= 0) {
        front.show_person(state.friends[result.chosen]);
    }

    ui.hints(
        {{PRESS_ACCEPT, say("SELECT")},
         {PRESS_SQUARE, say("MY CARD")},
         {PRESS_BACK, say("LOG OUT")}}
    );
}

}  // namespace openrac::mpui::front
