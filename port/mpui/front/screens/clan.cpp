// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// CLAN: its members, its message and what the leader may do; without a clan, how to start one.

#include <algorithm>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The longest name the account service takes.
constexpr int kLongestName = 16;

void draw_without(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    const bool invited = front.invited() && state.invitation.clan != 0;
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    Area box = draw_box(ui, body);
    box = Area{box.middle_x() - 190.0f, box.y + 46.0f, 380.0f, box.h - 46.0f};
    paint.icon(Icon::PEOPLE, box.cut_top(46.0f), 44.0f, theme::kGold.faded(0.85f));
    box.cut_top(8.0f);
    paint.text(
        box.cut_top(theme::kTitle),
        invited ? say("CLAN INVITATION") : say("NO CLAN YET"),
        kHeadingText,
        theme::kBright,
        Align::CENTRE
    );
    paint.wrapped(
        box.cut_top(58.0f),
        invited ? say("{0} invites you {1}.", state.invitation.from, state.invitation.text)
        : state.social != 0
            ? say("A clan is a group with a name of its own, a message for its members and its own "
                  "row in the ranking. Start one, or wait for a clan's leader to invite you.")
            : say("Sign in with the launcher to start or join a clan."),
        kBodyText,
        theme::kGold,
        18.0f,
        Align::CENTRE
    );
    box.cut_top(10.0f);
    const auto row = [&box] {
        return box.cut_top(theme::kRow + 2.0f).inset(70.0f, 0.0f);
    };

    if (invited) {
        if (ui.command(row(), say("JOIN CLAN"), true, theme::kFriend)) {
            front.answer_invitation(true);
        }
        if (ui.command(row(), say("DECLINE"))) {
            front.answer_invitation(false);
        }
    }
    if (ui.command(row(), say("CREATE CLAN"), state.social != 0)) {
        openrac_front_command then{};
        then.kind = OPENRAC_FRONT_DO_CLAN;
        then.id = OPENRAC_FRONT_CLAN_CREATE;
        front.ask(
            say("CREATE CLAN"),
            say("The clan's name: up to 16 letters, numbers and spaces."),
            then,
            false,
            kLongestName
        );
    }
}

}  // namespace

void draw_clan(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();

    if (state.clan_name[0] == 0) {
        draw_without(front, body);
        ui.hints({{PRESS_ACCEPT, say("SELECT"), state.social != 0}, {PRESS_BACK, say("BACK")}});
        return;
    }

    Area side = body.cut_right(front.wide() ? 270.0f : 200.0f);
    body.cut_right(theme::kGap);
    // Those who were asked and have not answered stand in the list too, and are not counted.
    const auto members =
        std::count_if(state.clan, state.clan + state.clan_count, [](const auto& person) {
            return !has(person, OPENRAC_FRONT_INVITED);
        });
    const Area rows =
        draw_heading(ui, draw_box(ui, body), say("MEMBERS"), count_text(static_cast<int>(members)));
    ListSpec spec;
    spec.name = "clan rows";
    spec.count = state.clan_count;
    spec.key = [&state](int n) {
        return state.clan[n].key;
    };
    spec.empty = say("Looking for the members...");
    const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
        const openrac_front_person& person = state.clan[row.index];
        Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
        const bool asked = has(person, OPENRAC_FRONT_INVITED);
        const bool online = has(person, OPENRAC_FRONT_ONLINE_NOW) && !asked;
        Colour colour;
        const Icon mark =
            has(person, OPENRAC_FRONT_LEADER) ? Icon::CROWN : person_mark(person, colour);
        paint.icon(mark, line.cut_left(16.0f), 13.0f, theme::kGold);
        line.cut_left(4.0f);
        draw_card_icons(front, line.cut_right(36.0f), person, row.item.focused);
        line.cut_right(6.0f);
        paint.text(
            line.cut_left(line.w * 0.5f),
            person.name,
            kBodyText,
            online ? name_colour(person.flags, row.item.focused) : theme::kMuted
        );
        line.cut_left(6.0f);
        const std::string where = place_text(front, person.where, line.w);
        paint.text(
            line,
            asked                 ? say("Invited")
            : online              ? where.c_str()
            : person.seen[0] != 0 ? person.seen
                                  : say("Away"),
            kBodyText,
            theme::kMuted
        );
    });

    // ---- The clan itself ----

    // What it is and its message in one box, what you can do about it in another below.
    const int count = state.clan_leader != 0 ? 3 : 1;
    CommandBox commands(ui, side.cut_bottom(CommandBox::height(count)), count);
    side.cut_bottom(theme::kGap);
    Area box = draw_text_box(ui, side);
    Area title = box.cut_top(theme::kRow + 2.0f);

    if (state.clan_tag[0] != 0) {
        const std::string tag = "[" + std::string(state.clan_tag) + "]";
        const float name = paint.width(state.clan_name, kNameText) + theme::kPad;
        const float wide = second_width(name, paint.width(tag, kSmallText) + 1.0f, title.w);
        paint.text(title.cut_right(wide), tag, kSmallText, theme::kMuted, Align::RIGHT);
        title.cut_right(theme::kPad);
    }

    paint.text(title, state.clan_name, kNameText, theme::kBright);

    paint.fill({box.x, box.y, box.w, 1.0f}, theme::kLine);
    box.cut_top(5.0f);
    paint.wrapped(
        box,
        state.clan_message[0] != 0 ? state.clan_message : say("The leader has left no message."),
        kBodyText,
        state.clan_message[0] != 0 ? theme::kGold : theme::kMuted,
        18.0f
    );
    openrac_front_command then{};
    then.kind = OPENRAC_FRONT_DO_CLAN;

    if (state.clan_leader != 0) {
        if (ui.command(commands.row(), say("EDIT MESSAGE"))) {
            then.id = OPENRAC_FRONT_CLAN_MESSAGE;
            front.ask(
                say("CLAN MESSAGE"),
                say("Every member reads it here."),
                then,
                false,
                160,
                state.clan_message
            );
        }
        if (ui.command(commands.row(), say("INVITE PLAYER"))) {
            openrac_front_command invite{};
            invite.kind = OPENRAC_FRONT_DO_INVITE_CLAN;
            front.ask(say("INVITE TO CLAN"), say("The name of the player."), invite);
        }
        if (ui.command(commands.row(), say("DISBAND"))) {
            then.id = OPENRAC_FRONT_CLAN_DISBAND;
            front.confirm(
                say("DISBAND CLAN"),
                say("The clan and its record go away for every member. This cannot be undone."),
                then
            );
        }
    } else if (ui.command(commands.row(), say("LEAVE CLAN"))) {
        then.id = OPENRAC_FRONT_CLAN_LEAVE;
        front.confirm(say("LEAVE CLAN"), say("You need a new invitation to come back."), then);
    }

    if (result.chosen >= 0) {
        front.show_person(state.clan[result.chosen]);
    }

    ui.hints({{PRESS_ACCEPT, say("SELECT")}, {PRESS_BACK, say("BACK")}});
}

}  // namespace openrac::mpui::front
