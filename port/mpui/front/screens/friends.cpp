// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// FRIENDS: friends, requests, the players met lately and the blocked ones, with the selected
// player's card beside the list.

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

constexpr std::array<const char*, 4> kTabs{"FRIENDS", "REQUESTS", "RECENT", "BLOCKED"};

// The people of tab `tab`.
std::vector<const openrac_front_person*> people_of(const openrac_front_state& state, int tab) {
    std::vector<const openrac_front_person*> out;
    const auto add = [&out](const openrac_front_person* people, int count, auto&& keep) {
        for (int n = 0; n < count; ++n) {
            if (keep(people[n])) {
                out.push_back(&people[n]);
            }
        }
    };
    constexpr std::uint32_t kAsked = OPENRAC_FRONT_REQUESTED | OPENRAC_FRONT_INVITED;

    switch (tab) {
        case 0:
            add(state.friends, state.friend_count, [](const auto& person) {
                return !has(person, kAsked);
            });
            break;
        case 1:
            add(state.friends, state.friend_count, [](const auto& person) {
                return has(person, kAsked);
            });
            break;
        case 2:
            add(state.recent, state.recent_count, [](const auto&) { return true; });
            break;
        default:
            add(state.blocked, state.blocked_count, [](const auto&) { return true; });
            break;
    }

    return out;
}

void draw_row(Front& front, const ListRow& row, const openrac_front_person& person) {
    Painter& paint = front.paint();
    Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
    const bool online = has(person, OPENRAC_FRONT_ONLINE_NOW);
    const bool lit = row.item.focused;
    paint.dot(
        {line.x + 4.0f, line.middle_y()}, 3.2f, online ? theme::kFriend : theme::kMuted.faded(0.45f)
    );
    line.cut_left(14.0f);
    draw_card_icons(front, line.cut_right(36.0f), person, lit);
    line.cut_right(6.0f);
    draw_name(
        front,
        line.cut_left(line.w * 0.45f),
        person,
        online ? name_colour(person.flags, lit)
        : lit  ? theme::kBright
               : theme::kMuted
    );
    line.cut_left(6.0f);
    const char* where = has(person, OPENRAC_FRONT_REQUESTED) ? say("Wants to be friends")
                        : has(person, OPENRAC_FRONT_INVITED) ? say("Request sent")
                        : online                             ? person.where
                        : person.seen[0] != 0                ? person.seen
                                                             : say("Away");
    paint.text(
        line,
        place_text(front, where, line.w),
        kBodyText,
        has(person, OPENRAC_FRONT_JOINABLE) ? theme::kGold : theme::kMuted
    );
}

// The selected player: who they are and what you did together in one box, what to do now in another
// below it.
void draw_card(Front& front, Area area, const openrac_front_person* person) {
    Ui& ui = front.ui();
    Painter& paint = front.paint();

    if (person == nullptr) {
        const Area box = draw_text_box(ui, area);
        paint.icon(
            Icon::PEOPLE,
            {box.x, box.y + box.h * 0.25f, box.w, 34.0f},
            32.0f,
            theme::kMuted.faded(0.6f)
        );
        paint.wrapped(
            {box.x, box.y + box.h * 0.25f + 44.0f, box.w, 90.0f},
            say("Meet players in the lobby or in a game, then add them from their card. You can "
                "also add a friend by name."),
            kSmallText,
            theme::kMuted,
            16.0f,
            Align::CENTRE
        );
        return;
    }

    const int count = has(*person, OPENRAC_FRONT_REQUESTED) ? 2
                      : has(*person, OPENRAC_FRONT_BLOCKED) ? 1
                                                            : 3;
    CommandBox commands(ui, area.cut_bottom(CommandBox::height(count)), count);
    area.cut_bottom(theme::kGap);
    Area box = draw_text_box(ui, area);

    Area title = box.cut_top(theme::kRow);
    front.ui().ping(title.cut_right(42.0f), person->ping);
    paint.text(title, person->name, kNameText, name_colour(person->flags, true));
    Area line = box.cut_top(18.0f);
    draw_card_icons(front, line.cut_left(36.0f), *person, false);
    line.cut_left(2.0f);
    paint.text(line, describe_card(*person), kSmallText, theme::kGold);

    std::string facts =
        person->rank > 0 ? say("Rank {0}", std::to_string(person->rank)) : say("Not ranked");

    if (person->clan[0] != 0) {
        facts += "   " + say("Clan {0}", person->clan);
    }

    paint.text(box.cut_top(17.0f), facts, kSmallText, theme::kMuted);

    if (person->games > 0) {
        paint.text(
            box.cut_top(17.0f),
            say("Together: {0}, {1}",
                say_count(person->games, "{0} game", "{0} games"),
                say_count(std::max(person->wins, 0), "one|{0} won", "many|{0} won")),
            kSmallText,
            theme::kMuted
        );
    }

    const std::uint64_t key = person->key;

    if (has(*person, OPENRAC_FRONT_REQUESTED)) {
        if (ui.command(commands.row(), say("ACCEPT"), true, theme::kFriend)) {
            front.send(OPENRAC_FRONT_DO_ANSWER_FRIEND, 0, 1, key);
        }
        if (ui.command(commands.row(), say("DECLINE"))) {
            front.send(OPENRAC_FRONT_DO_ANSWER_FRIEND, 0, 0, key);
        }
    } else if (has(*person, OPENRAC_FRONT_BLOCKED)) {
        if (ui.command(commands.row(), say("UNBLOCK"))) {
            front.send(OPENRAC_FRONT_DO_BLOCK, 0, 0, key);
        }
    } else {
        if (has(*person, OPENRAC_FRONT_IS_FRIEND)) {
            if (ui.command(
                    commands.row(), say("JOIN GAME"), has(*person, OPENRAC_FRONT_JOINABLE)
                )) {
                front.send(OPENRAC_FRONT_DO_JOIN_PERSON, 0, 0, key);
            }
        } else if (ui.command(
                       commands.row(), say("ADD FRIEND"), !has(*person, OPENRAC_FRONT_INVITED)
                   )) {
            front.send(OPENRAC_FRONT_DO_ADD_FRIEND, 0, 0, key);
        }
        if (ui.command(commands.row(), say("WHISPER"), has(*person, OPENRAC_FRONT_ONLINE_NOW))) {
            openrac_front_command then{};
            then.kind = OPENRAC_FRONT_DO_WHISPER;
            then.key = key;
            front.ask(
                say("WHISPER"), say("To {0}. Nobody else sees it.", person->name), then, false, 62
            );
        }
        if (ui.command(commands.row(), say("OPEN CARD"))) {
            front.show_person(*person);
        }
    }
}

}  // namespace

void draw_friends(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    Ui& ui = front.ui();
    const Area top = cut_tabs(ui, body);

    // Requests that wait are counted on their tab.
    const auto waiting = people_of(state, 1).size();
    const std::string requests =
        waiting > 0 ? say("REQUESTS {0}", std::to_string(waiting)) : std::string(say(kTabs[1]));
    const std::array<std::string_view, 4> labels{
        say(kTabs[0]), requests, say(kTabs[2]), say(kTabs[3])
    };
    memory.friend_tab = ui.tabs(top, labels, memory.friend_tab);

    const std::vector<const openrac_front_person*> people = people_of(state, memory.friend_tab);
    const Area card = body.cut_right(front.wide() ? 256.0f : 190.0f);
    body.cut_right(theme::kGap);
    const Area rows = draw_box(ui, body);
    static constexpr std::array<const char*, 4> kEmpty{
        "No friends yet",
        "No request waits for you",
        "Play a game to meet someone",
        "You have blocked nobody"
    };
    static constexpr std::array<std::string_view, 4> kNames{
        "friend rows", "request rows", "recent rows", "blocked rows"
    };
    const auto tab = static_cast<std::size_t>(memory.friend_tab);
    ListSpec spec;
    spec.name = kNames[tab];
    spec.count = static_cast<int>(people.size());
    spec.key = [&people](int n) {
        return people[static_cast<std::size_t>(n)]->key;
    };
    spec.empty = state.social == 0 && tab < 2 ? say("Sign in with the launcher to have friends")
                                              : say(kEmpty[tab]);
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        draw_row(front, row, *people[static_cast<std::size_t>(row.index)]);
    });
    const openrac_front_person* selected =
        result.cursor >= 0 ? people[static_cast<std::size_t>(result.cursor)] : nullptr;
    draw_card(front, card, selected);

    if (result.chosen >= 0) {
        front.show_person(*selected);
    }
    if (ui.take(PRESS_SQUARE) && state.social != 0) {
        openrac_front_command then{};
        then.kind = OPENRAC_FRONT_DO_ADD_FRIEND;
        front.ask(
            say("ADD FRIEND"),
            say("The name of the player. They get a request and answer it when they like."),
            then
        );
    }

    ui.hints(
        {{PRESS_ACCEPT, say("SELECT"), selected != nullptr},
         {PRESS_SQUARE, say("ADD BY NAME"), state.social != 0},
         {PRESS_BACK, say("BACK")}}
    );
}

void draw_invite_popup(Front& front) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const Area area = begin_popup(front, "invite", 400.0f, 290.0f, say("INVITE PLAYER"));
    std::vector<const openrac_front_person*> online;

    for (int n = 0; n < state.friend_count; ++n) {
        const bool here =
            std::any_of(state.people, state.people + state.people_count, [&](const auto& person) {
                return person.key == state.friends[n].key;
            });

        if (has(state.friends[n], OPENRAC_FRONT_ONLINE_NOW) && !here) {
            online.push_back(&state.friends[n]);
        }
    }

    ListSpec spec;
    spec.name = "invite rows";
    spec.count = static_cast<int>(online.size());
    spec.key = [&online](int n) {
        return online[static_cast<std::size_t>(n)]->key;
    };
    spec.empty = say("No other friend is online now");
    const ListResult result = ui.list(area, spec, [&](const ListRow& row) {
        const openrac_front_person& person = *online[static_cast<std::size_t>(row.index)];
        Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
        const bool sent = has(person, OPENRAC_FRONT_INVITED);

        if (sent) {
            paint.icon(Icon::CHECK, line.cut_right(16.0f), 13.0f, theme::kFriend);
            line.cut_right(4.0f);
        }

        paint.text(
            line.cut_left(line.w * 0.48f),
            person.name,
            kBodyText,
            name_colour(person.flags, row.item.focused)
        );
        line.cut_left(6.0f);
        paint.text(
            line,
            sent ? say("Invited") : place_text(front, person.where, line.w),
            kBodyText,
            theme::kMuted
        );
    });

    if (result.chosen >= 0) {
        front.send(
            OPENRAC_FRONT_DO_INVITE, 0, 0, online[static_cast<std::size_t>(result.chosen)]->key
        );
    }

    ui.hints({{PRESS_ACCEPT, say("INVITE"), result.cursor >= 0}, {PRESS_BACK, say("DONE")}});

    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    }

    ui.end_layer();
}

}  // namespace openrac::mpui::front
