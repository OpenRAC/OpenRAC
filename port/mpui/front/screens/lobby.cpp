// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LOBBY: the server's chat rooms, the talk in this one, and who is in it. A 4:3 picture has no room
// for the list of rooms: L1 and R1 go through them there.

#include <algorithm>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// Returns the index of the room the player is in, or 0.
int room_here(const openrac_front_state& state) {
    for (int n = 0; n < state.room_count; ++n) {
        if (state.rooms[n].here != 0) {
            return n;
        }
    }

    return 0;
}

// Draws one player's row: a mark, the name, the devices.
void draw_player(Front& front, const ListRow& row, const openrac_front_person& person) {
    Area line = row.area.inset(theme::kPad * 0.35f, 0.0f);
    Colour colour;
    const Icon mark = person_mark(person, colour);
    front.paint().icon(mark, line.cut_left(16.0f), 13.0f, colour);
    line.cut_left(4.0f);
    draw_card_icons(front, line.cut_right(36.0f), person, row.item.focused);
    line.cut_right(4.0f);
    draw_name(front, line, person, name_colour(person.flags, row.item.focused));
}

}  // namespace

void draw_lobby(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const int here = room_here(state);
    int go = -1;
    bool on_rooms = false;

    // ---- The rooms ----

    if (front.wide()) {
        const Area rows = draw_heading(
            ui, draw_box(ui, body.cut_left(150.0f)), say("ROOMS"), count_text(state.room_count)
        );
        body.cut_left(theme::kGap);
        ListSpec spec;
        spec.name = "rooms";
        spec.count = state.room_count;
        spec.key = [&state](int n) {
            return static_cast<std::uint64_t>(state.rooms[n].id);
        };
        spec.empty = say("Looking...");
        const ListResult result = ui.list(rows, spec, [&](const ListRow& row) {
            const openrac_front_room& room = state.rooms[row.index];
            Area line = row.area.inset(theme::kPad * 0.5f, 0.0f);
            const Colour tone = room.here != 0     ? theme::kFriend
                                : row.item.focused ? theme::kBright
                                                   : theme::kGold;
            const std::string count = count_text(room.players);
            paint.text(
                line.cut_right(paint.width(count, kBodyText) + 1.0f),
                count,
                kBodyText,
                room.players > 0 ? tone : theme::kMuted,
                Align::RIGHT
            );
            line.cut_right(theme::kPad);
            paint.text(line, room.name, kBodyText, tone);
        });
        on_rooms = result.focused;
        go = result.chosen;
    }

    // ---- The players ----

    const Area side = body.cut_right(front.wide() ? 180.0f : 170.0f);
    body.cut_right(theme::kGap);
    const Area people =
        draw_heading(ui, draw_box(ui, side), say("PLAYERS"), count_text(state.people_count));

    // ---- The talk ----

    Area talk = draw_box(ui, body);
    const std::string_view room = state.room_count > 0 ? std::string_view(state.rooms[here].name)
                                                       : std::string_view(say("LOBBY"));
    std::string right;

    if (!front.wide() && state.room_count > 0) {
        right = say("Room {0} of {1}", std::to_string(here + 1), std::to_string(state.room_count));
    }

    Area head{talk.x, talk.y, talk.w, theme::kRow};
    talk = draw_heading(ui, talk, "", right);
    head.w -= right.empty() ? 0.0f : paint.width(right, kSmallText) + 10.0f;

    // What keeps this player from talking stands where the way to talk would.
    if (state.voice_trouble[0] != 0 && front.wide()) {
        const float name = paint.width(room, kNameText) + 2.0f * theme::kPad;
        const float wants = paint.width(state.voice_trouble, kSmallText) + 20.0f;
        Area trouble = head.cut_right(second_width(name, wants, head.w));
        head.cut_right(theme::kPad);
        paint.icon(Icon::MICROPHONE_OFF, trouble.cut_left(18.0f), 12.0f, theme::kWarning);
        paint.text(trouble, state.voice_trouble, kSmallText, theme::kWarning);
    } else if ((state.can_talk != 0 || state.voice_off != 0) && front.wide()) {
        // Hold to talk, lit while it is held, or the way to switch voice chat on.
        const bool on = state.talking != 0;
        const std::string_view label = state.voice_off != 0 ? say("TURN ON VOICE")
                                       : on                 ? say("TALKING")
                                                            : say("HOLD TO TALK");
        const float name = paint.width(room, kNameText) + 2.0f * theme::kPad;
        const float cue = ui.prompt_width(15.0f, PRESS_L2);
        const float wants = paint.width(label, kHeadingText) + cue + 8.0f;
        Area hold = head.cut_right(second_width(name, wants, head.w));
        head.cut_right(theme::kPad);
        ui.prompt({hold.x, hold.middle_y() - 7.5f}, 15.0f, PRESS_L2);
        hold.cut_left(cue + 6.0f);
        paint.text(hold, label, kHeadingText, on ? theme::kFriend : theme::kGold);
    }

    // At 4:3 the room's name steps through the rooms, by the shoulder buttons or its arrows.
    if (!front.wide() && state.room_count > 1) {
        const Area previous = head.cut_left(16.0f);
        const Item left = ui.item(make_id("room before"), previous);
        paint.icon(Icon::LEFT, previous, 11.0f, left.focused ? theme::kBright : theme::kGold);
        const Area name{head.x, head.y, head.w - 18.0f, head.h};
        head.cut_left(paint.text(name, room, kNameText, theme::kGold) + 2.0f);
        const Area next = head.cut_left(16.0f);
        const Item after = ui.item(make_id("room after"), next);
        paint.icon(Icon::RIGHT, next, 11.0f, after.focused ? theme::kBright : theme::kGold);

        if (left.chosen || ui.take(PRESS_L1)) {
            go = (here + state.room_count - 1) % state.room_count;
        } else if (after.chosen || ui.take(PRESS_R1)) {
            go = (here + 1) % state.room_count;
        }
    } else {
        head.cut_left(theme::kPad * 0.5f);
        paint.text(head, room, kNameText, theme::kGold);
    }

    const Area entry = talk.cut_bottom(24.0f);
    talk.cut_bottom(4.0f);
    draw_chat_lines(front, talk, "lobby talk");
    draw_chat_entry(front, entry, "lobby entry");
    ui.focus_first(make_id("lobby entry"));

    ListSpec spec;
    spec.name = "lobby players";
    spec.count = state.people_count;
    spec.key = [&state](int n) {
        return state.people[n].key;
    };
    spec.empty = say("Nobody here yet");
    const ListResult players = ui.list(people, spec, [&](const ListRow& row) {
        draw_player(front, row, state.people[row.index]);
    });

    // ---- What was chosen ----

    if (go >= 0 && go < state.room_count && state.rooms[go].here == 0) {
        front.memory().chat_scroll = 0.0f;
        front.send(OPENRAC_FRONT_DO_ROOM, state.rooms[go].id);
    }
    if (players.chosen >= 0) {
        front.show_person(state.people[players.chosen]);
    }
    if (ui.take(PRESS_SQUARE) && players.cursor >= 0) {
        // From the talk, Square goes to the players; among them it opens the card.
        if (players.focused) {
            front.show_person(state.people[players.cursor]);
        } else {
            ui.focus(make_id(spec.name, spec.key(players.cursor)));
        }
    }
    if (ui.take(PRESS_CIRCLE)) {
        front.show(Popup::QUICK);
    }
    if (ui.take(PRESS_CHAT)) {
        ui.focus(make_id("lobby entry"));
        ui.edit("lobby entry");
    }

    ui.hints(
        {{PRESS_ACCEPT,
          on_rooms          ? say("ENTER ROOM")
          : players.focused ? say("OPEN CARD")
                            : say("TYPE")},
         {PRESS_SQUARE, players.focused ? say("CARD") : say("PLAYERS")},
         {PRESS_CIRCLE, say("QUICK CHAT")},
         {PRESS_BACK, say("BACK")}}
    );
}

}  // namespace openrac::mpui::front
