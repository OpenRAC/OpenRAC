// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A player's card and what can be done from it: friendship, talk, sound, a report, and an admin's
// powers.

#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// How long a mute or a ban lasts, in minutes; 0 for ever.
constexpr std::array<int, 6> kMinutes{10, 60, 1440, 10'080, 43'200, 0};
constexpr std::array<const char*, 6> kMinuteNames{
    "10 minutes", "1 hour", "1 day", "1 week", "30 days", "For ever"
};

// How many of the lengths this player may give: a moderator's end before 30 days.
int lengths(const openrac_front_state& state) {
    if (state.penalty_limit == 0) {
        return static_cast<int>(kMinutes.size());
    }

    return static_cast<int>(std::ranges::count_if(kMinutes, [&state](int minutes) {
        return minutes != 0 && minutes <= state.penalty_limit;
    }));
}

// An action of the card.
struct Action {
    std::string label;
    bool enabled = true;
    Colour colour = theme::kGold;
    std::function<void()> run;
};

// Closes the popup on Back or Triangle.
void close_on_back(Front& front) {
    if (front.ui().take(PRESS_BACK)) {
        front.ui().sound(SOUND_BACK);
        front.close_popup();
    }
}

// Returns the clan's row for `key`, null for a player outside it.
const openrac_front_person* clan_row(const openrac_front_state& state, std::uint64_t key) {
    const openrac_front_person* const end = state.clan + state.clan_count;
    const openrac_front_person* const found =
        std::find_if(state.clan, end, [key](const auto& row) { return row.key == key; });
    return found == end ? nullptr : found;
}

// What the clan's leader may do about `person`: ask them in, take that back, or, for a member,
// remove them or hand the clan over.
void add_clan_actions(Front& front, const openrac_front_person& person, std::vector<Action>& out) {
    const openrac_front_state& state = front.state();
    const openrac_front_person* row = clan_row(state, person.key);
    const std::uint64_t key = person.key;
    const std::string name = person.name;

    if (row == nullptr) {
        if (person.clan[0] == 0 && !has(person, OPENRAC_FRONT_BLOCKED)) {
            out.push_back(
                {"INVITE TO CLAN",
                 has(person, OPENRAC_FRONT_ONLINE_NOW),
                 theme::kGold,
                 [&front, key] {
                     front.send(OPENRAC_FRONT_DO_INVITE_CLAN, 0, 0, key);
                     front.close_popup();
                 }}
            );
        }
        return;
    }
    if (has(*row, OPENRAC_FRONT_INVITED)) {
        out.push_back({"UNDO CLAN INVITE", true, theme::kGold, [&front, key] {
                           front.send(OPENRAC_FRONT_DO_CLAN, OPENRAC_FRONT_CLAN_WITHDRAW, 0, key);
                           front.close_popup();
                       }});
        return;
    }

    // In a room the card is full of the match's own actions, and the clan can wait.
    if (state.stage == OPENRAC_FRONT_STAGE_ROOM) {
        return;
    }

    const auto asked = [&front, key](int id, const char* title, std::string question) {
        return [&front, key, id, title, question = std::move(question)] {
            openrac_front_command then{};
            then.kind = OPENRAC_FRONT_DO_CLAN;
            then.id = id;
            then.key = key;
            front.close_popup();
            front.confirm(title, question, then);
        };
    };
    out.push_back(
        {"MAKE CLAN LEADER",
         true,
         theme::kGold,
         asked(
             OPENRAC_FRONT_CLAN_PROMOTE,
             "CLAN LEADER",
             "Make " + name + " the clan's leader? You stay in the clan as a member."
         )}
    );
    out.push_back(
        {"REMOVE FROM CLAN",
         true,
         theme::kGold,
         asked(OPENRAC_FRONT_CLAN_REMOVE, "REMOVE FROM CLAN", "Remove " + name + " from the clan?")}
    );
}

// Everything the player may do about `person`, in the order of the card.
std::vector<Action> actions_for(Front& front, const openrac_front_person& person) {
    const openrac_front_state& state = front.state();
    const std::uint64_t key = person.key;
    const std::string name = person.name;
    std::vector<Action> out;
    const auto close_and = [&front](int kind, int value, std::uint64_t to) {
        return [&front, kind, value, to] {
            front.send(kind, 0, value, to);
            front.close_popup();
        };
    };
    const auto keep_and = [&front](int kind, int value, std::uint64_t to) {
        return [&front, kind, value, to] {
            front.send(kind, 0, value, to);
        };
    };

    if (has(person, OPENRAC_FRONT_SELF)) {
        if (state.stage == OPENRAC_FRONT_STAGE_ROOM) {
            out.push_back({"TEAM AND SKIN", true, theme::kGold, [&front] {
                               front.close_popup();
                               front.show(Popup::PICKER);
                           }});
        }
        out.push_back({"MY STATS", true, theme::kGold, [&front] {
                           front.close_popup();
                           front.open(OPENRAC_FRONT_STATS);
                       }});
        out.push_back({"PRIVACY", true, theme::kGold, [&front] {
                           front.close_popup();
                           front.open(OPENRAC_FRONT_SETTINGS);
                       }});
        return out;
    }

    const bool online = has(person, OPENRAC_FRONT_ONLINE_NOW);
    const bool blocked = has(person, OPENRAC_FRONT_BLOCKED);

    if (has(person, OPENRAC_FRONT_REQUESTED)) {
        out.push_back(
            {"ACCEPT REQUEST",
             true,
             theme::kFriend,
             close_and(OPENRAC_FRONT_DO_ANSWER_FRIEND, 1, key)}
        );
        out.push_back(
            {"DECLINE", true, theme::kGold, close_and(OPENRAC_FRONT_DO_ANSWER_FRIEND, 0, key)}
        );
    } else if (has(person, OPENRAC_FRONT_IS_FRIEND)) {
        out.push_back(
            {"JOIN GAME",
             has(person, OPENRAC_FRONT_JOINABLE),
             theme::kGold,
             close_and(OPENRAC_FRONT_DO_JOIN_PERSON, 0, key)}
        );
    } else if (!blocked) {
        const bool sent = has(person, OPENRAC_FRONT_INVITED);
        out.push_back(
            {sent ? "REQUEST SENT" : "ADD FRIEND",
             !sent && state.social != 0,
             theme::kGold,
             keep_and(OPENRAC_FRONT_DO_ADD_FRIEND, 0, key)}
        );
    }

    out.push_back(
        {"WHISPER", online && !blocked, theme::kGold, [&front, key, name] {
             openrac_front_command then{};
             then.kind = OPENRAC_FRONT_DO_WHISPER;
             then.key = key;
             front.close_popup();
             front.ask("WHISPER", "To " + name + ". Nobody else sees it.", then, false, 62);
         }}
    );

    if (state.stage == OPENRAC_FRONT_STAGE_ROOM && person.slot < 0) {
        out.push_back(
            {"INVITE TO GAME", online, theme::kGold, close_and(OPENRAC_FRONT_DO_INVITE, 0, key)}
        );
    }
    if (state.clan_leader != 0) {
        add_clan_actions(front, person, out);
    }

    // The volume row stands here; draw_person_popup() draws it for the empty label.
    if (has(person, OPENRAC_FRONT_CAN_TALK)) {
        out.push_back({"", true, theme::kGold, {}});
        const bool muted = has(person, OPENRAC_FRONT_MUTED_VOICE);
        out.push_back(
            {muted ? "HEAR VOICE" : "MUTE VOICE",
             true,
             theme::kGold,
             keep_and(OPENRAC_FRONT_DO_MUTE_VOICE, muted ? 0 : 1, key)}
        );
    }

    const bool hidden = has(person, OPENRAC_FRONT_MUTED_CHAT);
    out.push_back(
        {hidden ? "SHOW MESSAGES" : "HIDE MESSAGES",
         true,
         theme::kGold,
         keep_and(OPENRAC_FRONT_DO_MUTE_CHAT, hidden ? 0 : 1, key)}
    );

    if (state.stage == OPENRAC_FRONT_STAGE_ROOM) {
        const bool pings = has(person, OPENRAC_FRONT_MUTED_PINGS);
        out.push_back(
            {pings ? "SHOW PINGS" : "HIDE PINGS",
             true,
             theme::kGold,
             keep_and(OPENRAC_FRONT_DO_MUTE_PINGS, pings ? 0 : 1, key)}
        );
    }
    if (has(person, OPENRAC_FRONT_IS_FRIEND)) {
        out.push_back(
            {"REMOVE FRIEND", true, theme::kGold, [&front, key, name] {
                 openrac_front_command then{};
                 then.kind = OPENRAC_FRONT_DO_REMOVE_FRIEND;
                 then.key = key;
                 front.close_popup();
                 front.confirm("REMOVE FRIEND", "Remove " + name + " from your friends?", then);
             }}
        );
    }

    out.push_back(
        {blocked ? "UNBLOCK" : "BLOCK",
         true,
         theme::kGold,
         keep_and(OPENRAC_FRONT_DO_BLOCK, blocked ? 0 : 1, key)}
    );
    out.push_back({"REPORT", true, theme::kGold, [&front] {
                       front.memory().reason = 0;
                       front.memory().share = false;
                       front.memory().prompt.clear();
                       front.close_popup();
                       front.show(Popup::REPORT);
                   }});

    return out;
}

// The head of the card: name, device, rank, ping, and whether they talk.
void draw_head(Front& front, Area area, const openrac_front_person& person) {
    Painter& paint = front.paint();
    Area title = area.cut_top(theme::kRow + 1.0f);

    if (has(person, OPENRAC_FRONT_TALKING)) {
        Area talking = title.cut_right(72.0f);
        paint.icon(Icon::TALKING, talking.cut_left(16.0f), 13.0f, theme::kFriend);
        talking.cut_left(4.0f);
        paint.text(talking, "talking", kBodyText, theme::kFriend);
    }

    const float wide = paint.text(title, person.name, {Font::PLAIN, 20.0f}, theme::kBright);
    title.cut_left(wide + 8.0f);

    if (person.tag[0] != 0) {
        paint.text(title, "#" + std::string(person.tag), kSmallText, theme::kMuted);
    }

    Area line = area;
    front.ui().ping(line.cut_right(44.0f), person.ping);
    draw_card_icons(front, line.cut_left(36.0f), person, false);
    line.cut_left(2.0f);
    std::string facts = describe_card(person);

    if (has(person, OPENRAC_FRONT_GUEST)) {
        facts += "    Guest";
    } else if (person.rank > 0) {
        facts += "    Rank " + std::to_string(person.rank);
    }
    if (person.clan[0] != 0) {
        facts += "    " + std::string(person.clan);
    }
    if (has(person, OPENRAC_FRONT_ADMIN | OPENRAC_FRONT_HEAD_ADMIN)) {
        facts += "    Admin";
    } else if (has(person, OPENRAC_FRONT_MODERATOR)) {
        facts += "    Moderator";
    }

    paint.text(line, facts, kBodyText, theme::kGold);
}

// The powers of an admin or the host, then what the two players did together.
void draw_right(Front& front, Area area, const openrac_front_person& person) {
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const auto row = [&area] {
        return area.cut_top(theme::kRow);
    };

    struct Power {
        int bit;
        const char* label;
    };

    static constexpr std::array<Power, 6> kPowers{{
        {OPENRAC_FRONT_POWER_TEAM, "MOVE TEAM"},
        {OPENRAC_FRONT_POWER_KICK, "KICK..."},
        {OPENRAC_FRONT_POWER_MUTE_CHAT, "MUTE CHAT..."},
        {OPENRAC_FRONT_POWER_MUTE_VOICE, "MUTE MIC..."},
        {OPENRAC_FRONT_POWER_RENAME, "RENAME..."},
        {OPENRAC_FRONT_POWER_BAN, "BAN..."},
    }};

    if (person.powers != 0) {
        const bool host =
            (person.powers & (OPENRAC_FRONT_POWER_BAN | OPENRAC_FRONT_POWER_MUTE_CHAT)) == 0;
        paint.text(
            area.cut_top(18.0f).inset(theme::kPad, 0.0f),
            host                                             ? "Host"
            : has(front.state().me, OPENRAC_FRONT_MODERATOR) ? "Moderator"
                                                             : "Admin",
            kSmallText,
            theme::kMuted
        );

        for (const Power& power : kPowers) {
            if ((person.powers & static_cast<std::uint32_t>(power.bit)) == 0) {
                continue;
            }
            if (!ui.action(row(), power.label, true)) {
                continue;
            }

            front.close_popup();

            if (power.bit == OPENRAC_FRONT_POWER_TEAM) {
                front.send(OPENRAC_FRONT_DO_ADMIN, power.bit, 0, person.key);
            } else {
                Memory& memory = front.memory();
                memory.power = power.bit;
                memory.minutes = 1;
                memory.reason = 0;
                memory.prompt.clear();
                front.show(Popup::PENALTY);
            }
        }

        area.cut_top(4.0f);
        paint.fill({area.x, area.y, area.w, 1.0f}, theme::kLine);
        area.cut_top(4.0f);
    }

    // The two players' history; one's own card shows the record instead.
    const bool own = has(person, OPENRAC_FRONT_SELF);
    const openrac_front_state& state = front.state();
    area = area.inset(theme::kPad, 0.0f);
    paint.text(
        area.cut_top(20.0f),
        own ? std::string("Your record") : "You and " + std::string(person.name),
        kSmallText,
        theme::kMuted
    );
    const auto fact = [&](std::string_view label, const std::string& value) {
        if (area.h < theme::kRow) {
            return;
        }

        Area line = area.cut_top(theme::kRow);
        line.cut_left(paint.text(line, label, kBodyText, theme::kGold) + theme::kPad);
        paint.text(line, value, kBodyText, theme::kBright, Align::RIGHT);
    };

    if (person.version[0] != 0) {
        fact("Version", person.version);
    }
    if (own) {
        fact("Rank", person.rank > 0 ? std::to_string(person.rank) : "-");
        fact("Wins", count_text(person.wins));
        fact("Losses", count_text(state.losses));
        return;
    }
    if (person.games <= 0) {
        paint.wrapped(area, "You have not played together yet.", kBodyText, theme::kGold, 17.0f);
        return;
    }

    fact("Games", count_text(person.games));
    fact("Wins", count_text(person.wins));

    if (person.last_map[0] != 0) {
        fact("Last", person.last_map);
    }
}

}  // namespace

void draw_person_popup(Front& front) {
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    Memory& memory = front.memory();
    const openrac_front_person* person = memory.person == front.state().me.key
                                             ? &front.state().me
                                             : front.find_person(memory.person);
    constexpr float kWidth = 444.0f;

    // They left while the card was open.
    if (person == nullptr) {
        Area area = begin_popup(front, "person", kWidth, 120.0f, memory.person_name);
        paint.wrapped(area, "This player is not here any more.", kBodyText, theme::kGold, 18.0f);
        ui.hints({{PRESS_BACK, "CLOSE"}});
        close_on_back(front);
        ui.end_layer();
        return;
    }

    const std::vector<Action> actions = actions_for(front, *person);
    const float rows = static_cast<float>(std::clamp<std::size_t>(actions.size(), 7, 10));
    Area area = begin_popup(front, "person", kWidth, 112.0f + rows * theme::kRow, "PLAYER DETAILS");
    draw_head(front, area.cut_top(44.0f), *person);
    paint.fill({area.x, area.y + 2.0f, area.w, 1.3f}, theme::kLine);
    area.cut_top(9.0f);
    Area left = area.cut_left(area.w * 0.54f);
    area.cut_left(5.0f);
    paint.fill({area.x, area.y, 1.6f, area.h}, theme::kLine);
    area.cut_left(6.0f);

    for (const Action& action : actions) {
        const Area line = left.cut_top(theme::kRow);

        if (action.label.empty()) {
            float share = static_cast<float>(person->volume) / 200.0f;
            const std::string value = std::to_string(person->volume) + "%";

            if (ui.slider(line, "VOLUME", share, 0.05f, value)) {
                front.send(
                    OPENRAC_FRONT_DO_VOLUME, 0, static_cast<int>(share * 200.0f + 0.5f), person->key
                );
            }
        } else if (ui.action(line, action.label, action.enabled, action.colour)) {
            action.run();
        }
    }

    draw_right(front, area, *person);
    ui.hints({{PRESS_ACCEPT, "SELECT"}, {PRESS_BACK, "CLOSE"}});
    close_on_back(front);
    ui.end_layer();
}

void draw_report_popup(Front& front) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    Memory& memory = front.memory();
    const bool shares = state.report_issuer[0] != 0;
    const float rows = static_cast<float>(state.reason_count + (shares ? 1 : 0)) * theme::kRow;
    Area area = begin_popup(front, "report", 400.0f, 172.0f + rows, "REPORT " + memory.person_name);
    paint.wrapped(
        area.cut_top(36.0f),
        "The server's admins see your report with the last lines of chat. The player is not told "
        "who sent it.",
        kSmallText,
        theme::kMuted,
        16.0f
    );

    for (int n = 0; n < state.reason_count; ++n) {
        const Area line = area.cut_top(theme::kRow);
        const Item it = ui.item(make_id("reason", static_cast<std::uint64_t>(n)), line);
        const bool on = memory.reason == n;
        paint.dot({line.x + 11.0f, line.middle_y()}, 5.0f, theme::kLine);
        paint.dot(
            {line.x + 11.0f, line.middle_y()},
            3.4f,
            on ? theme::kFriend : theme::kPopup.with_alpha(1.0f)
        );
        paint.text(
            Area{line.x + 24.0f, line.y, line.w - 24.0f, line.h},
            state.reasons[n],
            kBodyText,
            it.focused ? theme::kBright : theme::kGold
        );

        if (it.chosen) {
            memory.reason = n;
        }
    }

    // Nothing leaves this server unless the player says so.
    if (shares) {
        ui.toggle(
            area.cut_top(theme::kRow), "ALSO SEND TO " + capitals(state.report_issuer), memory.share
        );
    }

    area.cut_top(6.0f);
    ui.text_field(
        area.cut_top(24.0f), "report note", memory.prompt, "What happened? (optional)", 80
    );
    area.cut_top(6.0f);

    if (ui.command(area.cut_top(theme::kRow + 2.0f), "SEND REPORT")) {
        front.send(
            OPENRAC_FRONT_DO_REPORT,
            memory.reason,
            shares && memory.share ? 1 : 0,
            memory.person,
            memory.prompt
        );
        front.close_popup();
    }

    ui.hints({{PRESS_ACCEPT, "SELECT"}, {PRESS_BACK, "CANCEL"}});
    close_on_back(front);
    ui.end_layer();
}

void draw_penalty_popup(Front& front) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Memory& memory = front.memory();
    const bool mutes = memory.power == OPENRAC_FRONT_POWER_MUTE_CHAT
                       || memory.power == OPENRAC_FRONT_POWER_MUTE_VOICE;
    const bool timed = memory.power == OPENRAC_FRONT_POWER_BAN || (mutes && state.game_mutes == 0);
    const char* title = memory.power == OPENRAC_FRONT_POWER_BAN          ? "BAN"
                        : memory.power == OPENRAC_FRONT_POWER_KICK       ? "KICK"
                        : memory.power == OPENRAC_FRONT_POWER_RENAME     ? "RENAME"
                        : memory.power == OPENRAC_FRONT_POWER_MUTE_VOICE ? "MUTE MICROPHONE"
                                                                         : "MUTE CHAT";
    const char* effect = memory.power == OPENRAC_FRONT_POWER_KICK ? "They leave this game now."
                         : memory.power == OPENRAC_FRONT_POWER_RENAME
                             ? "They have to choose another name to play here again."
                             : "Until this game ends.";
    Area area = begin_popup(
        front, "penalty", 400.0f, 192.0f, std::string(title) + " " + memory.person_name
    );

    if (state.reason_count > 0) {
        memory.reason = std::clamp(memory.reason, 0, state.reason_count - 1);
        const int step = ui.option(area.cut_top(theme::kRow), "WHY:", state.reasons[memory.reason]);

        if (step != 0) {
            memory.reason =
                (memory.reason + (step < 0 ? state.reason_count - 1 : 1)) % state.reason_count;
        }
    }

    const Area length = area.cut_top(theme::kRow);

    if (timed) {
        const int count = std::max(lengths(state), 1);
        memory.minutes = std::clamp(memory.minutes, 0, count - 1);
        const int step =
            ui.option(length, "FOR:", kMinuteNames[static_cast<std::size_t>(memory.minutes)]);

        if (step != 0) {
            memory.minutes = (memory.minutes + (step < 0 ? count - 1 : 1)) % count;
        }
    } else {
        front.paint().text(length.inset(theme::kPad, 0.0f), effect, kSmallText, theme::kMuted);
    }

    area.cut_top(6.0f);
    ui.text_field(
        area.cut_top(24.0f), "penalty reason", memory.prompt, "In your own words (optional)", 80
    );
    area.cut_top(10.0f);

    // The player is told the ready reason, or the words written instead.
    if (ui.command(area.cut_top(theme::kRow + 2.0f), title)) {
        const bool own = memory.prompt.find_first_not_of(' ') != std::string::npos;
        front.send(
            OPENRAC_FRONT_DO_ADMIN,
            memory.power,
            timed ? kMinutes[static_cast<std::size_t>(memory.minutes)] : 0,
            memory.person,
            own                      ? std::string_view(memory.prompt)
            : state.reason_count > 0 ? std::string_view(state.reasons[memory.reason])
                                     : std::string_view()
        );
        front.close_popup();
    }

    ui.hints({{PRESS_ACCEPT, "SELECT"}, {PRESS_BACK, "CANCEL"}});
    close_on_back(front);
    ui.end_layer();
}

}  // namespace openrac::mpui::front
